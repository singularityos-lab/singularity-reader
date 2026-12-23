# singularity-reader

> [!IMPORTANT]
> Report bugs and request features in the
> [Singularity Desktop tracker](https://github.com/singularityos-lab/singularity-desktop/issues/new/choose).

Reader for the [Singularity Desktop Environment](https://github.com/singularityos-lab): read, annotate and sign PDF documents.

## Requirements

- [Meson](https://mesonbuild.com/) ≥ 1.0
- [Foundation](https://github.com/mirkobrombin/foundation-lang) 1.7
- poppler-glib, gnutls
- [SIT](https://github.com/singularityos-lab/sit) and [libsinty](https://github.com/singularityos-lab/libsinty)

## Build & Install

```sh
meson setup build
meson compile -C build
meson install -C build
```

## Third-party code

- `legacy/vapi/poppler-glib.vapi`: Vala bindings generated with vapigen from the [Poppler](https://poppler.freedesktop.org/) GObject introspection data.

## License

GPL-3.0-only - see [LICENSE](LICENSE).

## Use of Generative AI

Maintainers may use generative AI tools as assistants while working on singularity-reader. Non-trivial assisted commits disclose the tool, model, and scope of the work.

AI tools may assist with code comments, documentation, repetitive code, and issue triage. Maintainers make project decisions and review every assisted change before it is merged.

Use these trailers for non-trivial assisted commits:

```plain
Assisted-by: <tool>:<model-version>
AI-Scope: <what the tool generated and the prompt or a short prompt summary>
```

Single-line completions, renames, and formatting changes do not need trailers.

Coding agents must also follow [AGENTS.md](AGENTS.md) before changing files,
creating commits, or opening pull requests.
