namespace Singularity.Apps.Reader {

    public class ReadTogether : Object {
        public const string KIND = "Pdf";

        private class Known {
            public string id;
            public string data;
        }

        public Singularity.Collab.Session session { get; private set; }
        public bool hosting { get; private set; }
        public string title { get; private set; }
        public string file_name { get; private set; default = ""; }
        public bool read_only { get; private set; default = false; }
        private Gee.HashMap<string, int> pages_of_people = new Gee.HashMap<string, int> ();
        private Singularity.Collab.Record record;
        private Singularity.Collab.Document base_part;
        private Singularity.Collab.Document notes;
        private Singularity.Collab.FileShare files;
        private ReaderDocument? document = null;
        private Gee.HashMap<int, Gee.ArrayList<Known>> pages = new Gee.HashMap<int, Gee.ArrayList<Known>> ();
        private Gee.HashMap<string, int> where = new Gee.HashMap<string, int> ();
        private bool applying = false;
        private ulong changed_id = 0;
        private ulong reloaded_id = 0;
        private ulong raw_id = 0;

        public signal void people_changed ();
        public signal void base_changed ();
        public signal void ended ();

        public ReadTogether (string kind_title, bool hosting) {
            this.hosting = hosting;
            title = kind_title;
            record = new Singularity.Collab.Record ();
            base_part = new Singularity.Collab.Document ();
            notes = new Singularity.Collab.Document ();
            record.add ("base", base_part);
            record.add ("notes", notes);
            session = new Singularity.Collab.Session (KIND, kind_title, record);
            files = new Singularity.Collab.FileShare ((data) => {
                if (session.id != "") Singularity.Collab.Client.get_default ().whisper (session.id, data);
            });
            raw_id = Singularity.Collab.Client.get_default ().raw.connect ((sid, who, data) => {
                if (sid == session.id) files.handle (who, data);
            });
            notes.changed.connect ((key, value, who) => apply_remote (key, value, who));
            base_part.changed.connect ((key, value, who) => {
                if (key == "v" && !hosting) base_changed ();
            });
            record.presence.connect ((who, state) => {
                pages_of_people[who] = (int) state.get_int_member_with_default ("pg", -1);
                people_changed ();
            });
            session.person_joined.connect (() => people_changed ());
            session.person_left.connect ((name) => {
                pages_of_people.unset (name);
                people_changed ();
            });
            session.closed.connect (() => {
                detach ();
                ended ();
            });
        }

        public static string cache_dir () {
            return Path.build_filename (Environment.get_user_cache_dir (), "singularity-reader", "together");
        }

        public void host (ReaderDocument doc, string name) throws Error {
            file_name = name;
            var copy = write_copy (doc, name);
            files.serve_file (copy, name);
            base_part.set ("name", name);
            base_part.set ("v", "1");
            attach (doc);
        }

        private File write_copy (ReaderDocument doc, string name) throws Error {
            string dir = Path.build_filename (cache_dir (), "hosted-" + Uuid.string_random ().substring (0, 8));
            DirUtils.create_with_parents (dir, 0700);
            var copy = File.new_for_path (Path.build_filename (dir, name));
            FileUtils.set_data (copy.get_path (), doc.current_bytes ());
            return copy;
        }

        public void join (string session_id, string snapshot, string role, string from) {
            read_only = role == "view";
            record.load (snapshot);
            file_name = base_part.get ("name") ?? "";
            session.join (session_id, from);
        }

        public async File fetch_base () throws Error {
            if (!Singularity.Collab.FileShare.valid_path (file_name) || file_name.contains ("/")) throw new IOError.INVALID_FILENAME (_("The shared document has an invalid name"));
            string dir = Path.build_filename (cache_dir (), session.id);
            DirUtils.create_with_parents (dir, 0700);
            var target = File.new_for_path (Path.build_filename (dir, file_name));
            var part = File.new_for_path (Path.build_filename (dir, "." + file_name + ".part"));
            yield files.fetch (file_name, part);
            part.move (target, FileCopyFlags.OVERWRITE);
            return target;
        }

        public void attach (ReaderDocument doc) {
            detach_document ();
            document = doc;
            pages.clear ();
            where.clear ();
            for (int i = 0; i < doc.n_pages; i++) {
                var list = new Gee.ArrayList<Known> ();
                int k = 0;
                foreach (var annot in shareable (doc, i)) {
                    var known = new Known ();
                    known.id = "p%d-%d".printf (i, k++);
                    known.data = serialize (doc, i, annot);
                    list.add (known);
                    where[known.id] = i;
                }
                pages[i] = list;
            }
            applying = true;
            foreach (var e in notes.values ().entries) apply_remote (e.key, e.value, "");
            foreach (string key in notes.keys ()) {
                if (notes.get (key) == null && where.has_key (key)) apply_remote (key, null, "");
            }
            applying = false;
            changed_id = doc.page_changed.connect (on_page_changed);
            reloaded_id = doc.reloaded.connect (on_reloaded);
        }

        private void detach_document () {
            if (document != null) {
                if (changed_id != 0) document.disconnect (changed_id);
                if (reloaded_id != 0) document.disconnect (reloaded_id);
            }
            changed_id = 0;
            reloaded_id = 0;
            document = null;
        }

        public void detach () {
            detach_document ();
            if (raw_id != 0) Singularity.Collab.Client.get_default ().disconnect (raw_id);
            raw_id = 0;
        }

        public async void stop () {
            yield session.stop ();
            detach ();
        }

        public void show_page (int page) {
            var p = new Json.Object ();
            p.set_int_member ("pg", page);
            record.set_presence (p);
        }

        public Gee.Map<string, int> people_pages () {
            return pages_of_people.read_only_view;
        }

        private void on_reloaded () {
            if (!hosting || document == null) return;
            try {
                var copy = write_copy (document, file_name);
                files.serve_file (copy, file_name);
                foreach (string key in notes.keys ()) notes.remove (key);
                int v = int.parse (base_part.get ("v") ?? "1") + 1;
                base_part.set ("v", v.to_string ());
                attach (document);
            } catch (Error e) {
                warning ("together: %s", e.message);
            }
        }

        private static bool supported (Poppler.Annot annot) {
            switch (annot.get_annot_type ()) {
                case Poppler.AnnotType.HIGHLIGHT:
                case Poppler.AnnotType.UNDERLINE:
                case Poppler.AnnotType.STRIKE_OUT:
                case Poppler.AnnotType.SQUIGGLY:
                case Poppler.AnnotType.TEXT:
                case Poppler.AnnotType.FREE_TEXT:
                case Poppler.AnnotType.INK:
                    return true;
                default:
                    return false;
            }
        }

        private static Gee.List<Poppler.Annot> shareable (ReaderDocument doc, int index) {
            var list = new Gee.ArrayList<Poppler.Annot> ();
            foreach (var mapping in doc.page (index).get_annot_mapping ()) {
                if (supported (mapping.annot)) list.add (mapping.annot);
            }
            return list;
        }

        private static Json.Array numbers (double[] values) {
            var a = new Json.Array ();
            foreach (double v in values) a.add_double_element (Math.round (v * 100) / 100);
            return a;
        }

        private static string serialize (ReaderDocument doc, int index, Poppler.Annot annot) {
            var o = new Json.Object ();
            o.set_int_member ("pg", index);
            o.set_int_member ("t", (int) annot.get_annot_type ());
            var r = annot.get_rectangle ();
            o.set_array_member ("r", numbers ({ r.x1, r.y1, r.x2, r.y2 }));
            var color = annot.get_color ();
            if (color != null) o.set_string_member ("c", Geometry.hex (color));
            o.set_string_member ("x", annot.get_contents () ?? "");
            var markup = annot as Poppler.AnnotMarkup;
            if (markup != null) {
                o.set_string_member ("a", markup.get_label () ?? "");
                o.set_double_member ("o", Math.round (markup.get_opacity () * 100) / 100);
            }
            var text_markup = annot as Poppler.AnnotTextMarkup;
            if (text_markup != null) {
                var quads = new Json.Array ();
                var list = text_markup.get_quadrilaterals ();
                for (uint i = 0; i < list.length; i++) {
                    var q = list.index (i);
                    quads.add_array_element (numbers ({ q.p1.x, q.p1.y, q.p2.x, q.p2.y, q.p3.x, q.p3.y, q.p4.x, q.p4.y }));
                }
                o.set_array_member ("q", quads);
            }
#if POPPLER_INK
            var ink = annot as Poppler.AnnotInk;
            if (ink != null) {
                var paths = new Json.Array ();
                foreach (var path in ink.get_ink_list ()) {
                    double[] flat = {};
                    foreach (var p in path.get_points ()) {
                        flat += p.x;
                        flat += p.y;
                    }
                    paths.add_array_element (numbers (flat));
                }
                o.set_array_member ("i", paths);
                double width;
                if (annot.get_border_width (out width)) o.set_double_member ("w", width);
            }
#endif
            return Singularity.Collab.Shared.encode (o);
        }

        private Gee.ArrayList<Known> page_list (int index) {
            var list = pages[index];
            if (list == null) {
                list = new Gee.ArrayList<Known> ();
                pages[index] = list;
            }
            return list;
        }

        private void on_page_changed (int index) {
            if (applying || document == null) return;
            if (read_only) return;
            var known = page_list (index);
            string[] current = {};
            foreach (var annot in shareable (document, index)) current += serialize (document, index, annot);
            var next = new Gee.ArrayList<Known> ();
            if (current.length == known.size) {
                for (int i = 0; i < current.length; i++) {
                    var k = known[i];
                    if (k.data != current[i]) {
                        k.data = current[i];
                        notes.set (k.id, current[i]);
                    }
                    next.add (k);
                }
            } else {
                int i = 0, j = 0;
                while (i < current.length || j < known.size) {
                    if (i < current.length && j < known.size && current[i] == known[j].data) {
                        next.add (known[j]);
                        i++;
                        j++;
                    } else if (i < current.length && (current.length > known.size || j >= known.size)) {
                        var k = new Known ();
                        k.id = Uuid.string_random ();
                        k.data = current[i];
                        next.add (k);
                        where[k.id] = index;
                        notes.set (k.id, current[i]);
                        i++;
                    } else {
                        notes.remove (known[j].id);
                        where.unset (known[j].id);
                        j++;
                    }
                }
            }
            pages[index] = next;
        }

        private int position (int index, string id) {
            var list = page_list (index);
            for (int i = 0; i < list.size; i++) if (list[i].id == id) return i;
            return -1;
        }

        private void apply_remote (string id, string? value, string who) {
            if (document == null) return;
            bool was = applying;
            applying = true;
            if (where.has_key (id)) {
                int index = where[id];
                int pos = position (index, id);
                var current = shareable (document, index);
                if (pos >= 0 && pos < current.size) {
                    if (value != null && page_list (index)[pos].data == value) {
                        applying = was;
                        return;
                    }
                    Annotations.remove (document, index, current[pos]);
                    page_list (index).remove_at (pos);
                }
                where.unset (id);
            }
            if (value != null) {
                var o = Singularity.Collab.Shared.decode (value);
                int index = o != null ? (int) o.get_int_member_with_default ("pg", -1) : -1;
                if (index >= 0 && index < document.n_pages && create (index, o)) {
                    var k = new Known ();
                    k.id = id;
                    var list = shareable (document, index);
                    k.data = list.size > 0 ? serialize (document, index, list[list.size - 1]) : value;
                    page_list (index).add (k);
                    where[id] = index;
                }
            }
            applying = was;
        }

        private static double[] floats (Json.Array? a) {
            double[] v = {};
            if (a == null) return v;
            for (uint i = 0; i < a.get_length (); i++) v += a.get_double_element (i);
            return v;
        }

        private static Poppler.Point point (double x, double y) {
            var p = Poppler.Point ();
            p.x = x;
            p.y = y;
            return p;
        }

        private bool create (int index, Json.Object o) {
            var r = floats (o.has_member ("r") ? o.get_array_member ("r") : null);
            if (r.length != 4) return false;
            var rect = Geometry.rect (r[0], r[1], r[2], r[3]);
            var type = (Poppler.AnnotType) o.get_int_member_with_default ("t", 0);
            Poppler.Annot annot;
            switch (type) {
                case Poppler.AnnotType.HIGHLIGHT:
                case Poppler.AnnotType.UNDERLINE:
                case Poppler.AnnotType.STRIKE_OUT:
                case Poppler.AnnotType.SQUIGGLY: {
                    var quads = new GLib.Array<Poppler.Quadrilateral> ();
                    var list = o.has_member ("q") ? o.get_array_member ("q") : null;
                    if (list == null) return false;
                    for (uint i = 0; i < list.get_length (); i++) {
                        var q = floats (list.get_array_element (i));
                        if (q.length != 8) continue;
                        var quad = Poppler.Quadrilateral ();
                        quad.p1 = point (q[0], q[1]);
                        quad.p2 = point (q[2], q[3]);
                        quad.p3 = point (q[4], q[5]);
                        quad.p4 = point (q[6], q[7]);
                        quads.append_val (quad);
                    }
                    if (quads.length == 0) return false;
                    if (type == Poppler.AnnotType.UNDERLINE) annot = new Poppler.AnnotTextMarkup.underline (document.doc, rect, quads);
                    else if (type == Poppler.AnnotType.STRIKE_OUT) annot = new Poppler.AnnotTextMarkup.strikeout (document.doc, rect, quads);
                    else if (type == Poppler.AnnotType.SQUIGGLY) annot = new Poppler.AnnotTextMarkup.squiggly (document.doc, rect, quads);
                    else annot = new Poppler.AnnotTextMarkup.highlight (document.doc, rect, quads);
                    break;
                }
                case Poppler.AnnotType.TEXT: {
                    var note = new Poppler.AnnotText (document.doc, rect);
                    note.set_icon (Poppler.AnnotTextIcon.NOTE);
                    annot = note;
                    break;
                }
                case Poppler.AnnotType.FREE_TEXT:
                    annot = new Poppler.AnnotFreeText (document.doc, rect);
                    break;
#if POPPLER_INK
                case Poppler.AnnotType.INK: {
                    if (!Annotations.ink_supported ()) return false;
                    var ink = new Poppler.AnnotInk (document.doc, rect);
                    if (o.has_member ("w")) ink.set_border_width (o.get_double_member ("w"));
                    annot = ink;
                    break;
                }
#endif
                default:
                    return false;
            }
            string hex = o.get_string_member_with_default ("c", "");
            if (hex != "") annot.set_color (Geometry.color (hex));
            annot.set_contents (o.get_string_member_with_default ("x", ""));
            var markup = annot as Poppler.AnnotMarkup;
            if (markup != null) {
                if (o.has_member ("o")) markup.set_opacity (o.get_double_member ("o"));
                markup.set_label (o.get_string_member_with_default ("a", ""));
            }
            annot.set_flags (annot.get_flags () | Poppler.AnnotFlag.PRINT);
            document.page (index).add_annot (annot);
#if POPPLER_INK
            var ink = annot as Poppler.AnnotInk;
            if (ink != null) {
                Poppler.Path[] paths = {};
                var list = o.has_member ("i") ? o.get_array_member ("i") : null;
                for (uint i = 0; list != null && i < list.get_length (); i++) {
                    var flat = floats (list.get_array_element (i));
                    Poppler.Point[] points = new Poppler.Point[flat.length / 2];
                    for (int k = 0; k + 1 < flat.length; k += 2) points[k / 2] = point (flat[k], flat[k + 1]);
                    if (points.length > 0) paths += new Poppler.Path.from_array ((owned) points);
                }
                ink.set_ink_list (paths);
            }
#endif
            document.changed (index);
            return true;
        }
    }
}
