#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <foundation/runtime.h>
#include <gnutls/gnutls.h>
#include <gnutls/x509.h>
#include <gnutls/abstract.h>
#include <gnutls/pkcs12.h>
#include <gnutls/pkcs7.h>
#include <gnutls/pkcs11.h>
#include <gnutls/crypto.h>
#include <gnutls/ocsp.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))

typedef struct {
    uint8_t *data;
    size_t len;
    size_t room;
} Buffer;

typedef struct ReaderSignKey ReaderSignKey;
typedef struct ReaderCms ReaderCms;

typedef struct {
    int status;
    char *signer;
    char *signer_dn;
    char *issuer;
    char *serial;
    int64_t not_before;
    int64_t not_after;
    int64_t signing_time;
    int64_t timestamp_time;
    bool timestamped;
    char *message;
    char *ocsp_url;
} ReaderVerifyResult;

static void *
grown (void *old, size_t size)
{
    void *fresh = realloc (old, size > 0 ? size : 1);
    if (fresh == NULL)
        abort ();
    return fresh;
}

static void *
cleared (size_t count, size_t size)
{
    void *fresh = calloc (count, size);
    if (fresh == NULL)
        abort ();
    return fresh;
}

static char *
copy_text (const char *text)
{
    if (text == NULL)
        return NULL;
    size_t size = strlen (text) + 1;
    return memcpy (grown (NULL, size), text, size);
}

static char *
copy_part (const char *text, size_t length)
{
    char *fresh = cleared (length + 1, 1);
    memcpy (fresh, text, strnlen (text, length));
    return fresh;
}

static char *
filled (const char *shape, ...)
{
    va_list values;
    va_start (values, shape);
    int length = vsnprintf (NULL, 0, shape, values);
    va_end (values);
    char *fresh = cleared ((size_t) length + 1, 1);
    va_start (values, shape);
    vsnprintf (fresh, (size_t) length + 1, shape, values);
    va_end (values);
    return fresh;
}

static Buffer *
buffer_new (void)
{
    return cleared (1, sizeof (Buffer));
}

static void
buffer_append (Buffer *buffer, const void *data, size_t length)
{
    if (length == 0)
        return;
    if (buffer->len + length > buffer->room) {
        buffer->room = (buffer->len + length) * 2;
        buffer->data = grown (buffer->data, buffer->room);
    }
    memcpy (buffer->data + buffer->len, data, length);
    buffer->len += length;
}

static Buffer *
buffer_of (const void *data, size_t length)
{
    Buffer *fresh = buffer_new ();
    buffer_append (fresh, data, length);
    return fresh;
}

static void
buffer_free (Buffer *buffer)
{
    if (buffer == NULL)
        return;
    free (buffer->data);
    free (buffer);
}

static bool
read_file (const char *path, char **contents, size_t *length, char **error)
{
    FILE *file = fopen (path, "rb");
    if (file == NULL) {
        *error = filled ("Failed to open file \u201c%s\u201d: %s", path, strerror (errno));
        return false;
    }
    Buffer *all = buffer_new ();
    char part[16384];
    size_t got;
    while ((got = fread (part, 1, sizeof (part), file)) > 0)
        buffer_append (all, part, got);
    bool failed = ferror (file) != 0;
    int reason = errno;
    fclose (file);
    if (failed) {
        *error = filled ("Failed to read from file \u201c%s\u201d: %s", path, strerror (reason));
        buffer_free (all);
        return false;
    }
    buffer_append (all, "", 1);
    *length = all->len - 1;
    *contents = (char *) all->data;
    free (all);
    return true;
}

static bool
is_folder (const char *path)
{
    struct stat info;
    return stat (path, &info) == 0 && S_ISDIR (info.st_mode);
}

static int64_t
unix_of (int year, int month, int day, int hour, int minute, int second)
{
    static const int lengths[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (year < 1 || month < 1 || month > 12 || day < 1 || day > lengths[month - 1] + (month == 2 && leap)
        || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
        return 0;
    int64_t y = month <= 2 ? year - 1 : year;
    int64_t era = y / 400;
    int64_t of_era = y - era * 400;
    int64_t of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int64_t days = era * 146097 + of_era * 365 + of_era / 4 - of_era / 100 + of_year - 719468;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}

static const uint8_t OID_DATA[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x01 };
static const uint8_t OID_SIGNED_DATA[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x02 };
static const uint8_t OID_SHA256[] = { 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01 };
static const uint8_t OID_CONTENT_TYPE[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x03 };
static const uint8_t OID_MESSAGE_DIGEST[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x04 };
static const uint8_t OID_SIGNING_CERT_V2[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x10, 0x02, 0x2f };
static const uint8_t OID_TIMESTAMP_TOKEN[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x10, 0x02, 0x0e };
static const uint8_t OID_RSA[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01 };
static const uint8_t OID_ECDSA_SHA256[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02 };
static const uint8_t OID_ENVELOPED_DATA[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x03 };
static const uint8_t OID_AES256_CBC[] = { 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01, 0x2a };
static const uint8_t OID_AES128_CBC[] = { 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01, 0x02 };
static const uint8_t OID_DES_EDE3_CBC[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x03, 0x07 };

struct ReaderSignKey {
    gnutls_privkey_t key;
    gnutls_x509_crt_t *certs;
    unsigned int n_certs;
};

struct ReaderCms {
    ReaderSignKey *key;
    Buffer *signed_attrs;
    Buffer *signature;
    Buffer *token;
};

static void
der_len (Buffer *out, size_t len)
{
    if (len < 128) {
        uint8_t b = (uint8_t) len;
        buffer_append (out, &b, 1);
        return;
    }
    uint8_t tmp[8];
    int n = 0;
    while (len > 0) {
        tmp[n++] = (uint8_t) (len & 0xff);
        len >>= 8;
    }
    uint8_t first = 0x80 | n;
    buffer_append (out, &first, 1);
    for (int i = n - 1; i >= 0; i--)
        buffer_append (out, &tmp[i], 1);
}

static void
der_tlv (Buffer *out, uint8_t tag, const uint8_t *data, size_t len)
{
    buffer_append (out, &tag, 1);
    der_len (out, len);
    if (len > 0)
        buffer_append (out, data, len);
}

static void
der_wrap (Buffer *out, uint8_t tag, Buffer *inner)
{
    der_tlv (out, tag, inner->data, inner->len);
    buffer_free (inner);
}

static void
der_oid (Buffer *out, const uint8_t *oid, size_t len)
{
    der_tlv (out, 0x06, oid, len);
}

static void
der_int_bytes (Buffer *out, const uint8_t *data, size_t len)
{
    while (len > 1 && data[0] == 0 && !(data[1] & 0x80)) {
        data++;
        len--;
    }
    Buffer *v = buffer_new ();
    if (len == 0 || (data[0] & 0x80)) {
        uint8_t z = 0;
        buffer_append (v, &z, 1);
    }
    if (len > 0)
        buffer_append (v, data, len);
    der_wrap (out, 0x02, v);
}

static void
der_small_int (Buffer *out, int value)
{
    uint8_t b = (uint8_t) value;
    der_tlv (out, 0x02, &b, 1);
}

static void
der_algorithm (Buffer *out, const uint8_t *oid, size_t len, bool null_params)
{
    Buffer *s = buffer_new ();
    der_oid (s, oid, len);
    if (null_params)
        der_tlv (s, 0x05, NULL, 0);
    der_wrap (out, 0x30, s);
}

static bool
der_read (const uint8_t *d, size_t total, size_t pos, uint8_t *tag, size_t *header, size_t *len)
{
    if (pos + 2 > total)
        return false;
    *tag = d[pos];
    uint8_t l = d[pos + 1];
    if (l < 128) {
        *header = 2;
        *len = l;
    } else {
        int n = l & 0x7f;
        if (n == 0 || n > 4 || pos + 2 + n > total)
            return false;
        size_t v = 0;
        for (int i = 0; i < n; i++)
            v = (v << 8) | d[pos + 2 + i];
        *header = 2 + n;
        *len = v;
    }
    return pos + *header + *len <= total;
}

static void
set_error (char **error, const char *what, int code)
{
    *error = filled ("%s: %s", what, code != 0 ? gnutls_strerror (code) : "failed");
}

static ReaderSignKey *
key_from_parts (gnutls_privkey_t key, gnutls_x509_crt_t *certs, unsigned int n)
{
    ReaderSignKey *k = cleared (1, sizeof (ReaderSignKey));
    k->key = key;
    k->certs = certs;
    k->n_certs = n;
    return k;
}

static ReaderSignKey *
reader_sign_key_pkcs12 (const char *path, const char *password, char **error)
{
    gnutls_global_init ();
    char *contents = NULL;
    size_t length = 0;
    if (!read_file (path, &contents, &length, error))
        return NULL;
    gnutls_datum_t datum = { (unsigned char *) contents, (unsigned int) length };
    gnutls_pkcs12_t p12;
    gnutls_pkcs12_init (&p12);
    int r = gnutls_pkcs12_import (p12, &datum, GNUTLS_X509_FMT_DER, 0);
    if (r < 0)
        r = gnutls_pkcs12_import (p12, &datum, GNUTLS_X509_FMT_PEM, 0);
    if (r < 0) {
        gnutls_pkcs12_deinit (p12);
        free (contents);
        set_error (error, "The certificate file could not be read", r);
        return NULL;
    }
    gnutls_x509_privkey_t xkey = NULL;
    gnutls_x509_crt_t *chain = NULL;
    unsigned int chain_len = 0;
    gnutls_x509_crt_t *extra = NULL;
    unsigned int extra_len = 0;
    r = gnutls_pkcs12_simple_parse (p12, password, &xkey, &chain, &chain_len, &extra, &extra_len, NULL, 0);
    gnutls_pkcs12_deinit (p12);
    free (contents);
    if (r < 0) {
        set_error (error, r == GNUTLS_E_MAC_VERIFY_FAILED || r == GNUTLS_E_DECRYPTION_FAILED ? "The password is not correct" : "The certificate file could not be opened", r);
        return NULL;
    }
    gnutls_privkey_t key;
    gnutls_privkey_init (&key);
    r = gnutls_privkey_import_x509 (key, xkey, GNUTLS_PRIVKEY_IMPORT_AUTO_RELEASE);
    if (r < 0) {
        gnutls_privkey_deinit (key);
        set_error (error, "The private key could not be used", r);
        return NULL;
    }
    unsigned int n = chain_len + extra_len;
    gnutls_x509_crt_t *all = cleared (n > 0 ? n : 1, sizeof (gnutls_x509_crt_t));
    for (unsigned int i = 0; i < chain_len; i++)
        all[i] = chain[i];
    for (unsigned int i = 0; i < extra_len; i++)
        all[chain_len + i] = extra[i];
    gnutls_free (chain);
    gnutls_free (extra);
    if (n == 0) {
        gnutls_privkey_deinit (key);
        free (all);
        set_error (error, "The file contains no certificate", 0);
        return NULL;
    }
    return key_from_parts (key, all, n);
}

static char *pin_value = NULL;

static int
pin_callback (void *userdata, int attempt, const char *token_url, const char *token_label, unsigned int flags, char *pin, size_t pin_max)
{
    (void) userdata;
    (void) token_url;
    (void) token_label;
    (void) flags;
    if (pin_value == NULL || attempt > 0)
        return -1;
    snprintf (pin, pin_max, "%s", pin_value);
    return 0;
}

static ReaderSignKey *
reader_sign_key_pkcs11 (const char *url, const char *pin, char **error)
{
    gnutls_global_init ();
    free (pin_value);
    pin_value = copy_text (pin);
    gnutls_pkcs11_set_pin_function (pin_callback, NULL);
    gnutls_privkey_t key;
    gnutls_privkey_init (&key);
    int r = gnutls_privkey_import_url (key, url, 0);
    if (r < 0) {
        gnutls_privkey_deinit (key);
        set_error (error, "The key on the card could not be opened", r);
        return NULL;
    }
    gnutls_x509_crt_t crt;
    gnutls_x509_crt_init (&crt);
    char *cert_url = copy_text (url);
    char *type = strstr (cert_url, "type=private");
    if (type != NULL)
        memcpy (type, "type=cert   ", 12);
    char *clean = cert_url;
    for (char *p = cert_url; *p; p++)
        if (*p != ' ')
            *clean++ = *p;
    *clean = 0;
    r = gnutls_x509_crt_import_url (crt, cert_url, 0);
    free (cert_url);
    if (r < 0) {
        gnutls_x509_crt_deinit (crt);
        gnutls_privkey_deinit (key);
        set_error (error, "The certificate on the card could not be read", r);
        return NULL;
    }
    gnutls_x509_crt_t *all = cleared (1, sizeof (gnutls_x509_crt_t));
    all[0] = crt;
    return key_from_parts (key, all, 1);
}

static void
reader_sign_key_free (ReaderSignKey *key)
{
    if (key == NULL)
        return;
    for (unsigned int i = 0; i < key->n_certs; i++)
        gnutls_x509_crt_deinit (key->certs[i]);
    free (key->certs);
    gnutls_privkey_deinit (key->key);
    free (key);
}

static char *
common_name (gnutls_x509_crt_t crt, bool issuer)
{
    char buf[512];
    size_t size = sizeof (buf);
    int r = issuer ? gnutls_x509_crt_get_issuer_dn_by_oid (crt, GNUTLS_OID_X520_COMMON_NAME, 0, 0, buf, &size)
                   : gnutls_x509_crt_get_dn_by_oid (crt, GNUTLS_OID_X520_COMMON_NAME, 0, 0, buf, &size);
    if (r >= 0)
        return copy_part (buf, size);
    gnutls_datum_t dn = { NULL, 0 };
    r = issuer ? gnutls_x509_crt_get_issuer_dn3 (crt, &dn, 0) : gnutls_x509_crt_get_dn3 (crt, &dn, 0);
    if (r < 0)
        return copy_text ("");
    char *s = copy_part ((const char *) dn.data, dn.size);
    gnutls_free (dn.data);
    return s;
}

static char *
reader_sign_key_subject (ReaderSignKey *key)
{
    return common_name (key->certs[0], false);
}

static Buffer *
build_signed_attrs (ReaderSignKey *key, const uint8_t *digest, size_t digest_len)
{
    Buffer *attrs[3];
    Buffer *a1 = buffer_new ();
    {
        Buffer *s = buffer_new ();
        der_oid (s, OID_CONTENT_TYPE, sizeof (OID_CONTENT_TYPE));
        Buffer *set = buffer_new ();
        der_oid (set, OID_DATA, sizeof (OID_DATA));
        der_wrap (s, 0x31, set);
        der_wrap (a1, 0x30, s);
    }
    attrs[0] = a1;
    Buffer *a2 = buffer_new ();
    {
        Buffer *s = buffer_new ();
        der_oid (s, OID_MESSAGE_DIGEST, sizeof (OID_MESSAGE_DIGEST));
        Buffer *set = buffer_new ();
        der_tlv (set, 0x04, digest, digest_len);
        der_wrap (s, 0x31, set);
        der_wrap (a2, 0x30, s);
    }
    attrs[1] = a2;
    Buffer *a3 = buffer_new ();
    {
        gnutls_datum_t der = { NULL, 0 };
        gnutls_x509_crt_export2 (key->certs[0], GNUTLS_X509_FMT_DER, &der);
        uint8_t hash[32];
        gnutls_hash_fast (GNUTLS_DIG_SHA256, der.data, der.size, hash);
        gnutls_free (der.data);
        gnutls_datum_t issuer = { NULL, 0 };
        gnutls_x509_crt_get_raw_issuer_dn (key->certs[0], &issuer);
        uint8_t serial[64];
        size_t serial_len = sizeof (serial);
        gnutls_x509_crt_get_serial (key->certs[0], serial, &serial_len);
        Buffer *certid = buffer_new ();
        der_tlv (certid, 0x04, hash, 32);
        Buffer *issuer_serial = buffer_new ();
        Buffer *names = buffer_new ();
        der_tlv (names, 0xa4, issuer.data, issuer.size);
        der_wrap (issuer_serial, 0x30, names);
        der_int_bytes (issuer_serial, serial, serial_len);
        der_wrap (certid, 0x30, issuer_serial);
        gnutls_free (issuer.data);
        Buffer *certid_seq = buffer_new ();
        der_wrap (certid_seq, 0x30, certid);
        Buffer *certs = buffer_new ();
        der_wrap (certs, 0x30, certid_seq);
        Buffer *signing_cert = buffer_new ();
        der_wrap (signing_cert, 0x30, certs);
        Buffer *s = buffer_new ();
        der_oid (s, OID_SIGNING_CERT_V2, sizeof (OID_SIGNING_CERT_V2));
        der_wrap (s, 0x31, signing_cert);
        der_wrap (a3, 0x30, s);
    }
    attrs[2] = a3;
    for (int i = 0; i < 3; i++) {
        for (int j = i + 1; j < 3; j++) {
            Buffer *x = attrs[i], *y = attrs[j];
            size_t m = MIN (x->len, y->len);
            int c = memcmp (x->data, y->data, m);
            if (c > 0 || (c == 0 && x->len > y->len)) {
                attrs[i] = y;
                attrs[j] = x;
            }
        }
    }
    Buffer *content = buffer_new ();
    for (int i = 0; i < 3; i++) {
        Buffer *x = attrs[i];
        buffer_append (content, x->data, x->len);
        buffer_free (x);
    }
    Buffer *set = buffer_new ();
    der_wrap (set, 0x31, content);
    return set;
}

static ReaderCms *
reader_cms_new (ReaderSignKey *key, const uint8_t *data, size_t length, char **error)
{
    uint8_t digest[32];
    gnutls_hash_fast (GNUTLS_DIG_SHA256, data, length, digest);
    Buffer *attrs = build_signed_attrs (key, digest, 32);
    gnutls_datum_t tbs = { attrs->data, attrs->len };
    gnutls_datum_t sig = { NULL, 0 };
    int r = gnutls_privkey_sign_data (key->key, GNUTLS_DIG_SHA256, 0, &tbs, &sig);
    if (r < 0) {
        buffer_free (attrs);
        set_error (error, "The document could not be signed", r);
        return NULL;
    }
    ReaderCms *cms = cleared (1, sizeof (ReaderCms));
    cms->key = key;
    cms->signed_attrs = attrs;
    cms->signature = buffer_new ();
    buffer_append (cms->signature, sig.data, sig.size);
    gnutls_free (sig.data);
    return cms;
}

static void
reader_cms_free (ReaderCms *cms)
{
    if (cms == NULL)
        return;
    buffer_free (cms->signed_attrs);
    buffer_free (cms->signature);
    if (cms->token != NULL)
        buffer_free (cms->token);
    free (cms);
}

static Buffer *
reader_timestamp_request_for_data (const uint8_t *data, size_t length)
{
    uint8_t hash[32];
    gnutls_hash_fast (GNUTLS_DIG_SHA256, data, length, hash);
    Buffer *req = buffer_new ();
    der_small_int (req, 1);
    Buffer *imprint = buffer_new ();
    der_algorithm (imprint, OID_SHA256, sizeof (OID_SHA256), true);
    der_tlv (imprint, 0x04, hash, 32);
    der_wrap (req, 0x30, imprint);
    uint8_t nonce[8];
    gnutls_rnd (GNUTLS_RND_NONCE, nonce, sizeof (nonce));
    nonce[0] &= 0x7f;
    nonce[0] |= 0x01;
    der_int_bytes (req, nonce, sizeof (nonce));
    uint8_t yes = 0xff;
    der_tlv (req, 0x01, &yes, 1);
    Buffer *out = buffer_new ();
    der_wrap (out, 0x30, req);
    return out;
}

static Buffer *
reader_cms_timestamp_request (ReaderCms *cms)
{
    return reader_timestamp_request_for_data (cms->signature->data, cms->signature->len);
}

static Buffer *
reader_timestamp_token_from_response (const uint8_t *data, size_t length, char **error)
{
    uint8_t tag;
    size_t header, len;
    if (!der_read (data, length, 0, &tag, &header, &len) || tag != 0x30) {
        *error = filled ("The timestamp response is not valid");
        return NULL;
    }
    size_t pos = header;
    size_t end = header + len;
    uint8_t st_tag;
    size_t st_header, st_len;
    if (!der_read (data, length, pos, &st_tag, &st_header, &st_len) || st_tag != 0x30) {
        *error = filled ("The timestamp response has no status");
        return NULL;
    }
    uint8_t it;
    size_t ih, il;
    if (!der_read (data, length, pos + st_header, &it, &ih, &il) || it != 0x02 || il < 1) {
        *error = filled ("The timestamp response has no status");
        return NULL;
    }
    int status = data[pos + st_header + ih + il - 1];
    if (status > 1) {
        *error = filled ("The timestamp service refused the request (status %d)", status);
        return NULL;
    }
    pos += st_header + st_len;
    uint8_t tt;
    size_t th, tl;
    if (pos >= end || !der_read (data, length, pos, &tt, &th, &tl) || tt != 0x30) {
        *error = filled ("The timestamp response has no token");
        return NULL;
    }
    return buffer_of (data + pos, th + tl);
}

static bool
reader_cms_add_timestamp_response (ReaderCms *cms, const uint8_t *data, size_t length, char **error)
{
    Buffer *token = reader_timestamp_token_from_response (data, length, error);
    if (token == NULL)
        return false;
    buffer_free (cms->token);
    cms->token = token;
    return true;
}

static Buffer *
reader_cms_encode (ReaderCms *cms)
{
    ReaderSignKey *key = cms->key;
    Buffer *signer = buffer_new ();
    der_small_int (signer, 1);
    {
        gnutls_datum_t issuer = { NULL, 0 };
        gnutls_x509_crt_get_raw_issuer_dn (key->certs[0], &issuer);
        uint8_t serial[64];
        size_t serial_len = sizeof (serial);
        gnutls_x509_crt_get_serial (key->certs[0], serial, &serial_len);
        Buffer *ias = buffer_new ();
        buffer_append (ias, issuer.data, issuer.size);
        der_int_bytes (ias, serial, serial_len);
        gnutls_free (issuer.data);
        der_wrap (signer, 0x30, ias);
    }
    der_algorithm (signer, OID_SHA256, sizeof (OID_SHA256), true);
    {
        uint8_t tag;
        size_t header, len;
        der_read (cms->signed_attrs->data, cms->signed_attrs->len, 0, &tag, &header, &len);
        der_tlv (signer, 0xa0, cms->signed_attrs->data + header, len);
    }
    int pk = gnutls_privkey_get_pk_algorithm (key->key, NULL);
    if (pk == GNUTLS_PK_EC)
        der_algorithm (signer, OID_ECDSA_SHA256, sizeof (OID_ECDSA_SHA256), false);
    else
        der_algorithm (signer, OID_RSA, sizeof (OID_RSA), true);
    der_tlv (signer, 0x04, cms->signature->data, cms->signature->len);
    if (cms->token != NULL) {
        Buffer *attr = buffer_new ();
        der_oid (attr, OID_TIMESTAMP_TOKEN, sizeof (OID_TIMESTAMP_TOKEN));
        Buffer *set = buffer_new ();
        buffer_append (set, cms->token->data, cms->token->len);
        der_wrap (attr, 0x31, set);
        Buffer *attr_seq = buffer_new ();
        der_wrap (attr_seq, 0x30, attr);
        der_wrap (signer, 0xa1, attr_seq);
    }
    Buffer *sd = buffer_new ();
    der_small_int (sd, 1);
    Buffer *algs = buffer_new ();
    der_algorithm (algs, OID_SHA256, sizeof (OID_SHA256), true);
    der_wrap (sd, 0x31, algs);
    Buffer *eci = buffer_new ();
    der_oid (eci, OID_DATA, sizeof (OID_DATA));
    der_wrap (sd, 0x30, eci);
    Buffer *certs = buffer_new ();
    for (unsigned int i = 0; i < key->n_certs; i++) {
        gnutls_datum_t der = { NULL, 0 };
        if (gnutls_x509_crt_export2 (key->certs[i], GNUTLS_X509_FMT_DER, &der) >= 0) {
            buffer_append (certs, der.data, der.size);
            gnutls_free (der.data);
        }
    }
    der_wrap (sd, 0xa0, certs);
    Buffer *signers = buffer_new ();
    der_wrap (signers, 0x30, signer);
    der_wrap (sd, 0x31, signers);
    Buffer *sd_seq = buffer_new ();
    der_wrap (sd_seq, 0x30, sd);
    Buffer *ci = buffer_new ();
    der_oid (ci, OID_SIGNED_DATA, sizeof (OID_SIGNED_DATA));
    der_wrap (ci, 0xa0, sd_seq);
    Buffer *out = buffer_new ();
    der_wrap (out, 0x30, ci);
    return out;
}

static int64_t
parse_generalized_time (const uint8_t *p, size_t len)
{
    if (len < 14)
        return 0;
    char buf[32] = { 0 };
    memcpy (buf, p, MIN (len, sizeof (buf) - 1));
    int y, mo, d, h, mi, s;
    if (sscanf (buf, "%4d%2d%2d%2d%2d%2d", &y, &mo, &d, &h, &mi, &s) != 6)
        return 0;
    return unix_of (y, mo, d, h, mi, s);
}

static int64_t
find_gen_time (const uint8_t *d, size_t len)
{
    for (size_t i = 0; i + 16 < len; i++) {
        if (d[i] == 0x18 && d[i + 1] >= 15 && d[i + 1] <= 24 && i + 2 + d[i + 1] <= len) {
            bool digits = true;
            for (int k = 0; k < 14; k++)
                if (d[i + 2 + k] < '0' || d[i + 2 + k] > '9')
                    digits = false;
            if (digits)
                return parse_generalized_time (d + i + 2, d[i + 1]);
        }
    }
    return 0;
}

static bool
contains_bytes (const uint8_t *hay, size_t hay_len, const uint8_t *needle, size_t len)
{
    if (len == 0 || hay_len < len)
        return false;
    for (size_t i = 0; i + len <= hay_len; i++)
        if (memcmp (hay + i, needle, len) == 0)
            return true;
    return false;
}

static gnutls_x509_trust_list_t
make_trust (const char *trust_dir)
{
    gnutls_x509_trust_list_t tl;
    gnutls_x509_trust_list_init (&tl, 0);
    gnutls_x509_trust_list_add_system_trust (tl, 0, 0);
    if (trust_dir != NULL && is_folder (trust_dir))
        gnutls_x509_trust_list_add_trust_dir (tl, trust_dir, NULL, GNUTLS_X509_FMT_PEM, 0, 0);
    return tl;
}

static gnutls_x509_crt_t
find_signer (gnutls_pkcs7_t p7, gnutls_pkcs7_signature_info_st *info)
{
    int count = gnutls_pkcs7_get_crt_count (p7);
    for (int i = 0; i < count; i++) {
        gnutls_datum_t raw = { NULL, 0 };
        if (gnutls_pkcs7_get_crt_raw2 (p7, i, &raw) < 0)
            continue;
        gnutls_x509_crt_t crt;
        gnutls_x509_crt_init (&crt);
        int r = gnutls_x509_crt_import (crt, &raw, GNUTLS_X509_FMT_DER);
        gnutls_free (raw.data);
        if (r < 0) {
            gnutls_x509_crt_deinit (crt);
            continue;
        }
        uint8_t serial[64];
        size_t serial_len = sizeof (serial);
        gnutls_x509_crt_get_serial (crt, serial, &serial_len);
        gnutls_datum_t issuer = { NULL, 0 };
        gnutls_x509_crt_get_raw_issuer_dn (crt, &issuer);
        bool match = true;
        if (info->signer_serial.size > 0) {
            const uint8_t *a = info->signer_serial.data;
            size_t al = info->signer_serial.size;
            const uint8_t *b = serial;
            size_t bl = serial_len;
            while (al > 1 && a[0] == 0) { a++; al--; }
            while (bl > 1 && b[0] == 0) { b++; bl--; }
            match = al == bl && memcmp (a, b, al) == 0;
        }
        if (match && info->issuer_dn.size > 0)
            match = issuer.size == info->issuer_dn.size && memcmp (issuer.data, info->issuer_dn.data, issuer.size) == 0;
        gnutls_free (issuer.data);
        if (match)
            return crt;
        gnutls_x509_crt_deinit (crt);
    }
    return NULL;
}

static ReaderVerifyResult *
reader_cms_verify (const uint8_t *cms, size_t cms_length, const uint8_t *data, size_t length, const char *trust_dir, bool timestamp_token)
{
    gnutls_global_init ();
    ReaderVerifyResult *res = cleared (1, sizeof (ReaderVerifyResult));
    res->status = 3;
    gnutls_pkcs7_t p7;
    gnutls_pkcs7_init (&p7);
    gnutls_datum_t in = { (unsigned char *) cms, (unsigned int) cms_length };
    int r = gnutls_pkcs7_import (p7, &in, GNUTLS_X509_FMT_DER);
    if (r < 0) {
        res->message = filled ("The signature data cannot be read: %s", gnutls_strerror (r));
        gnutls_pkcs7_deinit (p7);
        return res;
    }
    gnutls_pkcs7_signature_info_st info;
    memset (&info, 0, sizeof (info));
    r = gnutls_pkcs7_get_signature_info (p7, 0, &info);
    if (r < 0) {
        res->message = filled ("The signature has no signer: %s", gnutls_strerror (r));
        gnutls_pkcs7_deinit (p7);
        return res;
    }
    if (info.signing_time > 0)
        res->signing_time = (int64_t) info.signing_time;
    for (unsigned int i = 0;; i++) {
        char *oid = NULL;
        gnutls_datum_t v = { NULL, 0 };
        if (gnutls_pkcs7_get_attr (info.unsigned_attrs, i, &oid, &v, 0) < 0)
            break;
        if (oid != NULL && strcmp (oid, "1.2.840.113549.1.9.16.2.14") == 0) {
            res->timestamped = true;
            res->timestamp_time = find_gen_time (v.data, v.size);
        }
        gnutls_free (v.data);
    }
    gnutls_x509_crt_t signer = find_signer (p7, &info);
    if (signer == NULL) {
        res->status = 2;
        res->message = copy_text ("The signer certificate is missing");
        gnutls_pkcs7_signature_info_deinit (&info);
        gnutls_pkcs7_deinit (p7);
        return res;
    }
    res->signer = common_name (signer, false);
    gnutls_datum_t dn = { NULL, 0 };
    if (gnutls_x509_crt_get_dn3 (signer, &dn, 0) >= 0) {
        res->signer_dn = copy_part ((const char *) dn.data, dn.size);
        gnutls_free (dn.data);
    }
    res->issuer = common_name (signer, true);
    uint8_t serial[64];
    size_t serial_len = sizeof (serial);
    gnutls_x509_crt_get_serial (signer, serial, &serial_len);
    res->serial = cleared (serial_len * 3 + 1, 1);
    for (size_t i = 0; i < serial_len; i++)
        sprintf (res->serial + (i > 0 ? i * 3 - 1 : 0), "%s%02X", i > 0 ? ":" : "", serial[i]);
    res->not_before = (int64_t) gnutls_x509_crt_get_activation_time (signer);
    res->not_after = (int64_t) gnutls_x509_crt_get_expiration_time (signer);
    gnutls_datum_t aia = { NULL, 0 };
    for (int seq = 0; seq < 8; seq++) {
        unsigned int critical;
        if (gnutls_x509_crt_get_authority_info_access (signer, seq, GNUTLS_IA_OCSP_URI, &aia, &critical) >= 0) {
            res->ocsp_url = copy_part ((const char *) aia.data, aia.size);
            gnutls_free (aia.data);
            break;
        }
    }
    gnutls_datum_t content = { (unsigned char *) data, (unsigned int) length };
    if (timestamp_token) {
        r = gnutls_pkcs7_verify_direct (p7, signer, 0, NULL, 0);
        uint8_t hash[32];
        gnutls_hash_fast (GNUTLS_DIG_SHA256, data, length, hash);
        gnutls_datum_t embedded = { NULL, 0 };
        bool imprint = false;
        if (gnutls_pkcs7_get_embedded_data (p7, 0, &embedded) >= 0) {
            imprint = contains_bytes (embedded.data, embedded.size, hash, 32);
            res->timestamp_time = find_gen_time (embedded.data, embedded.size);
            gnutls_free (embedded.data);
        }
        res->timestamped = true;
        if (r < 0 || !imprint) {
            res->status = 2;
            res->message = copy_text (r < 0 ? gnutls_strerror (r) : "The timestamp does not match the document");
        }
    } else {
        r = gnutls_pkcs7_verify_direct (p7, signer, 0, &content, 0);
        if (r < 0) {
            res->status = 2;
            res->message = copy_text (gnutls_strerror (r));
        }
    }
    if (res->status != 2) {
        gnutls_x509_trust_list_t tl = make_trust (trust_dir);
        r = gnutls_pkcs7_verify (p7, tl, NULL, 0, 0, timestamp_token ? NULL : &content, 0);
        if (r >= 0) {
            res->status = 0;
        } else {
            res->status = 1;
            res->message = copy_text (gnutls_strerror (r));
        }
        gnutls_x509_trust_list_deinit (tl, 1);
    }
    gnutls_x509_crt_deinit (signer);
    gnutls_pkcs7_signature_info_deinit (&info);
    gnutls_pkcs7_deinit (p7);
    return res;
}

static void
reader_verify_result_free (ReaderVerifyResult *r)
{
    if (r == NULL)
        return;
    free (r->signer);
    free (r->signer_dn);
    free (r->issuer);
    free (r->serial);
    free (r->message);
    free (r->ocsp_url);
    free (r);
}

static Buffer *
reader_ocsp_request (const uint8_t *cms, size_t cms_length, const char *trust_dir, char **url)
{
    *url = NULL;
    gnutls_global_init ();
    gnutls_pkcs7_t p7;
    gnutls_pkcs7_init (&p7);
    gnutls_datum_t in = { (unsigned char *) cms, (unsigned int) cms_length };
    if (gnutls_pkcs7_import (p7, &in, GNUTLS_X509_FMT_DER) < 0) {
        gnutls_pkcs7_deinit (p7);
        return NULL;
    }
    gnutls_pkcs7_signature_info_st info;
    memset (&info, 0, sizeof (info));
    if (gnutls_pkcs7_get_signature_info (p7, 0, &info) < 0) {
        gnutls_pkcs7_deinit (p7);
        return NULL;
    }
    gnutls_x509_crt_t signer = find_signer (p7, &info);
    Buffer *result = NULL;
    if (signer != NULL) {
        gnutls_datum_t aia = { NULL, 0 };
        unsigned int critical;
        if (gnutls_x509_crt_get_authority_info_access (signer, 0, GNUTLS_IA_OCSP_URI, &aia, &critical) >= 0) {
            *url = copy_part ((const char *) aia.data, aia.size);
            gnutls_free (aia.data);
        }
        gnutls_x509_crt_t issuer = NULL;
        int count = gnutls_pkcs7_get_crt_count (p7);
        for (int i = 0; i < count && issuer == NULL; i++) {
            gnutls_datum_t raw = { NULL, 0 };
            if (gnutls_pkcs7_get_crt_raw2 (p7, i, &raw) < 0)
                continue;
            gnutls_x509_crt_t c;
            gnutls_x509_crt_init (&c);
            if (gnutls_x509_crt_import (c, &raw, GNUTLS_X509_FMT_DER) >= 0 && gnutls_x509_crt_check_issuer (signer, c) && !gnutls_x509_crt_equals (signer, c))
                issuer = c;
            else
                gnutls_x509_crt_deinit (c);
            gnutls_free (raw.data);
        }
        if (issuer == NULL) {
            gnutls_x509_trust_list_t tl = make_trust (trust_dir);
            gnutls_x509_crt_t found = NULL;
            if (gnutls_x509_trust_list_get_issuer (tl, signer, &found, GNUTLS_TL_GET_COPY) >= 0)
                issuer = found;
            gnutls_x509_trust_list_deinit (tl, 1);
        }
        if (issuer != NULL && *url != NULL) {
            gnutls_ocsp_req_t req;
            gnutls_ocsp_req_init (&req);
            if (gnutls_ocsp_req_add_cert (req, GNUTLS_DIG_SHA1, issuer, signer) >= 0) {
                gnutls_datum_t der = { NULL, 0 };
                if (gnutls_ocsp_req_export (req, &der) >= 0) {
                    result = buffer_of (der.data, der.size);
                    gnutls_free (der.data);
                }
            }
            gnutls_ocsp_req_deinit (req);
        }
        if (issuer != NULL)
            gnutls_x509_crt_deinit (issuer);
        gnutls_x509_crt_deinit (signer);
    }
    gnutls_pkcs7_signature_info_deinit (&info);
    gnutls_pkcs7_deinit (p7);
    return result;
}

static int
reader_ocsp_status (const uint8_t *response, size_t length)
{
    gnutls_ocsp_resp_t resp;
    gnutls_ocsp_resp_init (&resp);
    gnutls_datum_t in = { (unsigned char *) response, (unsigned int) length };
    int status = -1;
    if (gnutls_ocsp_resp_import (resp, &in) >= 0 && gnutls_ocsp_resp_get_status (resp) == GNUTLS_OCSP_RESP_SUCCESSFUL) {
        unsigned int cert_status = 0;
        if (gnutls_ocsp_resp_get_single (resp, 0, NULL, NULL, NULL, NULL, &cert_status, NULL, NULL, NULL, NULL) >= 0)
            status = (int) cert_status;
    }
    gnutls_ocsp_resp_deinit (resp);
    return status;
}

static Buffer *
reader_pkcs11_list (void)
{
    gnutls_global_init ();
    Buffer *list = buffer_new ();
    gnutls_pkcs11_obj_t *objs = NULL;
    unsigned int n = 0;
    if (gnutls_pkcs11_obj_list_import_url4 (&objs, &n, "pkcs11:", GNUTLS_PKCS11_OBJ_FLAG_CRT | GNUTLS_PKCS11_OBJ_FLAG_WITH_PRIVKEY) >= 0) {
        for (unsigned int i = 0; i < n; i++) {
            char *url = NULL;
            char label[256] = { 0 };
            size_t size = sizeof (label) - 1;
            gnutls_pkcs11_obj_get_info (objs[i], GNUTLS_PKCS11_OBJ_LABEL, label, &size);
            if (gnutls_pkcs11_obj_export_url (objs[i], GNUTLS_PKCS11_URL_GENERIC, &url) >= 0) {
                buffer_append (list, label, strlen (label));
                buffer_append (list, "\t", 1);
                char *type = strstr (url, "type=cert");
                if (type != NULL) {
                    buffer_append (list, url, (size_t) (type - url));
                    buffer_append (list, "type=private", 12);
                    buffer_append (list, type + 9, strlen (type + 9));
                } else {
                    buffer_append (list, url, strlen (url));
                }
                buffer_append (list, "", 1);
                gnutls_free (url);
            }
            gnutls_pkcs11_obj_deinit (objs[i]);
        }
        gnutls_free (objs);
    }
    return list;
}

static gnutls_x509_crt_t
load_certificate (const char *path, char **error)
{
    char *contents = NULL;
    size_t length = 0;
    if (!read_file (path, &contents, &length, error))
        return NULL;
    gnutls_datum_t datum = { (unsigned char *) contents, (unsigned int) length };
    gnutls_x509_crt_t crt;
    gnutls_x509_crt_init (&crt);
    int r = gnutls_x509_crt_import (crt, &datum, GNUTLS_X509_FMT_PEM);
    if (r < 0)
        r = gnutls_x509_crt_import (crt, &datum, GNUTLS_X509_FMT_DER);
    free (contents);
    if (r < 0) {
        gnutls_x509_crt_deinit (crt);
        set_error (error, "The certificate could not be read", r);
        return NULL;
    }
    return crt;
}

static Buffer *
reader_envelope_encrypt (const char *cert_path, const uint8_t *content, size_t length, char **error)
{
    gnutls_global_init ();
    gnutls_x509_crt_t crt = load_certificate (cert_path, error);
    if (crt == NULL)
        return NULL;
    gnutls_pubkey_t pub;
    gnutls_pubkey_init (&pub);
    int r = gnutls_pubkey_import_x509 (pub, crt, 0);
    if (r < 0 || gnutls_pubkey_get_pk_algorithm (pub, NULL) != GNUTLS_PK_RSA) {
        gnutls_pubkey_deinit (pub);
        gnutls_x509_crt_deinit (crt);
        set_error (error, "Only RSA certificates can be used for encryption", r < 0 ? r : 0);
        return NULL;
    }
    uint8_t cek[32], iv[16];
    gnutls_rnd (GNUTLS_RND_KEY, cek, sizeof (cek));
    gnutls_rnd (GNUTLS_RND_NONCE, iv, sizeof (iv));
    gnutls_datum_t plain_key = { cek, sizeof (cek) };
    gnutls_datum_t enc_key = { NULL, 0 };
    r = gnutls_pubkey_encrypt_data (pub, 0, &plain_key, &enc_key);
    gnutls_pubkey_deinit (pub);
    if (r < 0) {
        gnutls_x509_crt_deinit (crt);
        set_error (error, "The key could not be encrypted", r);
        return NULL;
    }
    size_t padded_len = (length / 16 + 1) * 16;
    uint8_t *padded = grown (NULL, padded_len);
    memcpy (padded, content, length);
    memset (padded + length, (int) (padded_len - length), padded_len - length);
    gnutls_cipher_hd_t cipher;
    gnutls_datum_t k = { cek, sizeof (cek) };
    gnutls_datum_t v = { iv, sizeof (iv) };
    r = gnutls_cipher_init (&cipher, GNUTLS_CIPHER_AES_256_CBC, &k, &v);
    if (r == 0) {
        r = gnutls_cipher_encrypt (cipher, padded, padded_len);
        gnutls_cipher_deinit (cipher);
    }
    if (r < 0) {
        free (padded);
        gnutls_free (enc_key.data);
        gnutls_x509_crt_deinit (crt);
        set_error (error, "The content could not be encrypted", r);
        return NULL;
    }
    gnutls_datum_t issuer = { NULL, 0 };
    gnutls_x509_crt_get_raw_issuer_dn (crt, &issuer);
    uint8_t serial[64];
    size_t serial_len = sizeof (serial);
    gnutls_x509_crt_get_serial (crt, serial, &serial_len);

    Buffer *ias = buffer_new ();
    buffer_append (ias, issuer.data, issuer.size);
    der_int_bytes (ias, serial, serial_len);
    Buffer *ktri = buffer_new ();
    der_small_int (ktri, 0);
    der_wrap (ktri, 0x30, ias);
    der_algorithm (ktri, OID_RSA, sizeof (OID_RSA), true);
    der_tlv (ktri, 0x04, enc_key.data, enc_key.size);
    Buffer *recipients = buffer_new ();
    der_wrap (recipients, 0x30, ktri);

    Buffer *alg = buffer_new ();
    der_oid (alg, OID_AES256_CBC, sizeof (OID_AES256_CBC));
    der_tlv (alg, 0x04, iv, sizeof (iv));
    Buffer *eci = buffer_new ();
    der_oid (eci, OID_DATA, sizeof (OID_DATA));
    der_wrap (eci, 0x30, alg);
    der_tlv (eci, 0x80, padded, padded_len);

    Buffer *env = buffer_new ();
    der_small_int (env, 0);
    der_wrap (env, 0x31, recipients);
    der_wrap (env, 0x30, eci);
    Buffer *env_seq = buffer_new ();
    der_wrap (env_seq, 0x30, env);
    Buffer *ci = buffer_new ();
    der_oid (ci, OID_ENVELOPED_DATA, sizeof (OID_ENVELOPED_DATA));
    der_wrap (ci, 0xa0, env_seq);
    Buffer *out = buffer_new ();
    der_wrap (out, 0x30, ci);

    free (padded);
    gnutls_free (enc_key.data);
    gnutls_free (issuer.data);
    gnutls_x509_crt_deinit (crt);
    return out;
}

static bool
enter (const uint8_t *d, size_t total, size_t *pos, uint8_t expect, size_t *end)
{
    uint8_t tag;
    size_t header, len;
    if (!der_read (d, total, *pos, &tag, &header, &len) || tag != expect)
        return false;
    *pos += header;
    if (end != NULL)
        *end = *pos + len;
    return true;
}

static bool
skip (const uint8_t *d, size_t total, size_t *pos)
{
    uint8_t tag;
    size_t header, len;
    if (!der_read (d, total, *pos, &tag, &header, &len))
        return false;
    *pos += header + len;
    return true;
}

static bool
int_equal (const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
    while (alen > 1 && a[0] == 0) {
        a++;
        alen--;
    }
    while (blen > 1 && b[0] == 0) {
        b++;
        blen--;
    }
    return alen == blen && memcmp (a, b, alen) == 0;
}

static Buffer *
reader_envelope_decrypt (ReaderSignKey *key, const uint8_t *d, size_t total, char **error)
{
    gnutls_global_init ();
    size_t pos = 0;
    if (!enter (d, total, &pos, 0x30, NULL) || !skip (d, total, &pos) || !enter (d, total, &pos, 0xa0, NULL)
        || !enter (d, total, &pos, 0x30, NULL) || !skip (d, total, &pos)) {
        *error = filled ("The recipient data is not valid");
        return NULL;
    }
    uint8_t tag;
    size_t header, len;
    if (der_read (d, total, pos, &tag, &header, &len) && tag == 0xa0)
        pos += header + len;
    size_t set_end;
    if (!enter (d, total, &pos, 0x31, &set_end)) {
        *error = filled ("The recipient data is not valid");
        return NULL;
    }
    gnutls_datum_t issuer = { NULL, 0 };
    gnutls_x509_crt_get_raw_issuer_dn (key->certs[0], &issuer);
    uint8_t serial[64];
    size_t serial_len = sizeof (serial);
    gnutls_x509_crt_get_serial (key->certs[0], serial, &serial_len);
    const uint8_t *enc_key = NULL;
    size_t enc_key_len = 0;
    while (pos < set_end) {
        size_t ri_end;
        if (!enter (d, total, &pos, 0x30, &ri_end))
            break;
        size_t p = pos;
        skip (d, total, &p);
        size_t ias_end;
        bool match = false;
        if (enter (d, total, &p, 0x30, &ias_end)) {
            size_t name_start = p;
            skip (d, total, &p);
            size_t name_len = p - name_start;
            size_t sp = p;
            if (der_read (d, total, sp, &tag, &header, &len) && tag == 0x02) {
                match = name_len == issuer.size && memcmp (d + name_start, issuer.data, name_len) == 0
                    && int_equal (d + sp + header, len, serial, serial_len);
            }
            p = ias_end;
            skip (d, total, &p);
            if (match && der_read (d, total, p, &tag, &header, &len) && tag == 0x04) {
                enc_key = d + p + header;
                enc_key_len = len;
            }
        }
        pos = ri_end;
        if (enc_key != NULL)
            break;
    }
    gnutls_free (issuer.data);
    if (enc_key == NULL) {
        *error = filled ("This certificate is not a recipient of the document");
        return NULL;
    }
    pos = set_end;
    size_t eci_end;
    if (!enter (d, total, &pos, 0x30, &eci_end) || !skip (d, total, &pos)) {
        *error = filled ("The recipient data is not valid");
        return NULL;
    }
    size_t alg_end;
    if (!enter (d, total, &pos, 0x30, &alg_end) || !der_read (d, total, pos, &tag, &header, &len) || tag != 0x06) {
        *error = filled ("The recipient data is not valid");
        return NULL;
    }
    const uint8_t *oid = d + pos + header;
    size_t oid_len = len;
    pos += header + len;
    const uint8_t *iv = NULL;
    size_t iv_len = 0;
    if (der_read (d, total, pos, &tag, &header, &len) && tag == 0x04) {
        iv = d + pos + header;
        iv_len = len;
    }
    pos = alg_end;
    Buffer *content = buffer_new ();
    if (der_read (d, total, pos, &tag, &header, &len) && tag == 0x80) {
        buffer_append (content, d + pos + header, len);
    } else if (tag == 0xa0) {
        size_t p = pos + header, e = pos + header + len;
        while (p < e && der_read (d, total, p, &tag, &header, &len)) {
            buffer_append (content, d + p + header, len);
            p += header + len;
        }
    }
    gnutls_cipher_algorithm_t algo;
    size_t key_len;
    if (oid_len == sizeof (OID_AES256_CBC) && memcmp (oid, OID_AES256_CBC, oid_len) == 0) {
        algo = GNUTLS_CIPHER_AES_256_CBC;
        key_len = 32;
    } else if (oid_len == sizeof (OID_AES128_CBC) && memcmp (oid, OID_AES128_CBC, oid_len) == 0) {
        algo = GNUTLS_CIPHER_AES_128_CBC;
        key_len = 16;
    } else if (oid_len == sizeof (OID_DES_EDE3_CBC) && memcmp (oid, OID_DES_EDE3_CBC, oid_len) == 0) {
        algo = GNUTLS_CIPHER_3DES_CBC;
        key_len = 24;
    } else {
        buffer_free (content);
        *error = filled ("The document uses an unsupported cipher");
        return NULL;
    }
    gnutls_datum_t cipher_key = { (unsigned char *) enc_key, (unsigned int) enc_key_len };
    gnutls_datum_t cek = { NULL, 0 };
    int r = gnutls_privkey_decrypt_data (key->key, 0, &cipher_key, &cek);
    if (r < 0 || cek.size != key_len || iv == NULL || content->len == 0 || content->len % (algo == GNUTLS_CIPHER_3DES_CBC ? 8 : 16) != 0) {
        if (cek.data != NULL)
            gnutls_free (cek.data);
        buffer_free (content);
        set_error (error, "The document key could not be decrypted", r < 0 ? r : 0);
        return NULL;
    }
    gnutls_cipher_hd_t hd;
    gnutls_datum_t v = { (unsigned char *) iv, (unsigned int) iv_len };
    r = gnutls_cipher_init (&hd, algo, &cek, &v);
    if (r == 0) {
        r = gnutls_cipher_decrypt (hd, content->data, content->len);
        gnutls_cipher_deinit (hd);
    }
    gnutls_free (cek.data);
    if (r < 0) {
        buffer_free (content);
        set_error (error, "The document content could not be decrypted", r);
        return NULL;
    }
    uint8_t pad = content->data[content->len - 1];
    if (pad >= 1 && pad <= 16 && pad <= content->len)
        content->len -= pad;
    return content;
}

static size_t step_of(const unsigned char *at, size_t left)
{
    unsigned char lead = at[0];
    size_t length = lead < 0x80 ? 1 : lead >= 0xC2 && lead < 0xE0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : lead >= 0xF0 && lead < 0xF5 ? 4 : 0;
    if (length == 0 || length > left)
        return 0;
    for (size_t i = 1; i < length; i++)
        if ((at[i] & 0xC0) != 0x80)
            return 0;
    if ((lead == 0xE0 && at[1] < 0xA0) || (lead == 0xED && at[1] > 0x9F) || (lead == 0xF0 && at[1] < 0x90) || (lead == 0xF4 && at[1] > 0x8F))
        return 0;
    return length;
}

static void give_text(fdn_string *result, const char *value)
{
    const unsigned char *source = (const unsigned char *)(value ? value : "");
    size_t length = strlen((const char *)source), at = 0, bad = 0;
    for (size_t i = 0; i < length;) {
        size_t step = step_of(source + i, length - i);
        bad += step == 0;
        i += step ? step : 1;
    }
    char *clean = malloc(length + bad * 2 + 1);
    if (!clean)
        return;
    for (size_t i = 0; i < length;) {
        size_t step = step_of(source + i, length - i);
        if (step == 0) {
            memcpy(clean + at, "\xEF\xBF\xBD", 3);
            at += 3;
            i++;
            continue;
        }
        memcpy(clean + at, source + i, step);
        at += step;
        i += step;
    }
    fdn_string found = fdn_string_static(clean, at);
    *result = foundation_runtime_string_copy(&found);
    free(clean);
}

static char *plain(const fdn_string *value) { return copy_part(value->data ? value->data : "", value->length); }

static void *pointer(uint64_t handle) { return (void *)(uintptr_t)handle; }

static uint64_t number(void *value) { return (uint64_t)(uintptr_t)value; }

static void give_problem(fdn_string *result, char *problem)
{
    if (!problem)
        return;
    give_text(result, problem);
    free(problem);
}

void reader_signing_buffer_free(uint64_t buffer) { buffer_free(pointer(buffer)); }

const uint8_t *reader_signing_buffer_data(uint64_t buffer) { return ((Buffer *)pointer(buffer))->data; }

uint64_t reader_signing_buffer_size(uint64_t buffer) { return ((Buffer *)pointer(buffer))->len; }

uint64_t reader_signing_key_file(const fdn_string *path, const fdn_string *password, fdn_string *message)
{
    char *problem = NULL, *place = plain(path), *secret = plain(password);
    ReaderSignKey *key = reader_sign_key_pkcs12(place, secret, &problem);
    free(place);
    free(secret);
    give_problem(message, problem);
    return number(key);
}

uint64_t reader_signing_key_card(const fdn_string *url, const fdn_string *pin, fdn_string *message)
{
    char *problem = NULL, *place = plain(url), *secret = plain(pin);
    ReaderSignKey *key = reader_sign_key_pkcs11(place, secret, &problem);
    free(place);
    free(secret);
    give_problem(message, problem);
    return number(key);
}

void reader_signing_key_free(uint64_t key) { reader_sign_key_free(pointer(key)); }

void reader_signing_key_subject(uint64_t key, fdn_string *result)
{
    char *subject = reader_sign_key_subject(pointer(key));
    give_text(result, subject);
    free(subject);
}

uint64_t reader_signing_cms(uint64_t key, const uint8_t *data, uint64_t length, fdn_string *message)
{
    char *problem = NULL;
    ReaderCms *cms = reader_cms_new(pointer(key), data, length, &problem);
    give_problem(message, problem);
    return number(cms);
}

void reader_signing_cms_free(uint64_t cms) { reader_cms_free(pointer(cms)); }

uint64_t reader_signing_cms_request(uint64_t cms) { return number(reader_cms_timestamp_request(pointer(cms))); }

int32_t reader_signing_cms_stamp(uint64_t cms, const uint8_t *data, uint64_t length, fdn_string *message)
{
    char *problem = NULL;
    bool added = reader_cms_add_timestamp_response(pointer(cms), data, length, &problem);
    give_problem(message, problem);
    return added;
}

uint64_t reader_signing_cms_encode(uint64_t cms) { return number(reader_cms_encode(pointer(cms))); }

uint64_t reader_signing_verify(const uint8_t *cms, uint64_t cms_length, const uint8_t *data, uint64_t length, const fdn_string *trust, int32_t token)
{
    char *folder = plain(trust);
    ReaderVerifyResult *result = reader_cms_verify(cms, cms_length, data, length, folder, token != 0);
    free(folder);
    return number(result);
}

void reader_signing_result_free(uint64_t result) { reader_verify_result_free(pointer(result)); }

int64_t reader_signing_result_number(uint64_t handle, int32_t which)
{
    const ReaderVerifyResult *result = pointer(handle);
    const int64_t values[] = { result->status, result->not_before, result->not_after, result->signing_time, result->timestamp_time, result->timestamped };
    return values[which];
}

int32_t reader_signing_result_text(uint64_t handle, int32_t which, fdn_string *text)
{
    const ReaderVerifyResult *result = pointer(handle);
    const char *values[] = { result->signer, result->signer_dn, result->issuer, result->serial, result->message, result->ocsp_url };
    if (!values[which])
        return 0;
    give_text(text, values[which]);
    return 1;
}

uint64_t reader_signing_data_request(const uint8_t *data, uint64_t length) { return number(reader_timestamp_request_for_data(data, length)); }

uint64_t reader_signing_token(const uint8_t *data, uint64_t length, fdn_string *message)
{
    char *problem = NULL;
    Buffer *token = reader_timestamp_token_from_response(data, length, &problem);
    give_problem(message, problem);
    return number(token);
}

uint64_t reader_signing_ocsp_request(const uint8_t *cms, uint64_t length, const fdn_string *trust, fdn_string *url, int32_t *known)
{
    char *folder = plain(trust), *address = NULL;
    Buffer *request = reader_ocsp_request(cms, length, folder, &address);
    free(folder);
    *known = address != NULL;
    give_problem(url, address);
    return number(request);
}

int32_t reader_signing_ocsp_status(const uint8_t *response, uint64_t length) { return reader_ocsp_status(response, length); }

uint64_t reader_signing_cards(void) { return number(reader_pkcs11_list()); }

uint64_t reader_signing_envelope(const fdn_string *certificate, const uint8_t *content, uint64_t length, fdn_string *message)
{
    char *problem = NULL, *place = plain(certificate);
    Buffer *envelope = reader_envelope_encrypt(place, content, length, &problem);
    free(place);
    give_problem(message, problem);
    return number(envelope);
}

uint64_t reader_signing_open_envelope(uint64_t key, const uint8_t *data, uint64_t length, fdn_string *message)
{
    char *problem = NULL;
    Buffer *content = reader_envelope_decrypt(pointer(key), data, length, &problem);
    give_problem(message, problem);
    return number(content);
}
