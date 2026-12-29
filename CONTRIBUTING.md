# Contributing to Vela

Vela is a beta Linux desktop environment with a C17 Wayland compositor, Vulkan renderer and Qt 6 user interface. Bug reports, reproducible tests, documentation fixes and code contributions are welcome.

## Before writing code

- Search existing issues and pull requests. For large changes, discuss the intended behavior and architecture in an issue first.
- Keep pull requests focused. Prefer fixing a regression to adding unrelated features in the same change.
- Open pull requests against `main`, fixes included: maintainers port fixes to the current `release/0.x` branch. Only a fix for code that `main` has since changed targets `release/0.x` directly ([release branches](docs/release-channels.md#release-branches)).
- Describe how the change affects AMD/RADV, NVIDIA, Intel, headless and nested sessions when relevant. A CPU-only CI pass does **not** prove a GPU/driver-specific fix.
- Use English for code, comments, log messages, commit messages and UI text (UI text is translated through Qt Linguist; see `*/i18n/`). Follow the surrounding style.

## Translations

All translation contributions (including new languages, translated strings and
corrections to existing translations) must be submitted through [Vela's Weblate
instance](https://translate.velade.org/). Do not open pull requests that manually
edit translated Qt Linguist (`.ts`) catalogs: they will not be accepted, to avoid
synchronization conflicts and duplicate work. Weblate submits translations to
GitHub automatically through its own pull requests.

For developers adding or changing English source strings, see the
[translation workflow](docs/development.md#translations).

## Build and test

See [the source build instructions](docs/development.md#build) and the rest of the [development guide](docs/development.md).

```sh
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

Stage new files with `git add` so Git-based checks include them. Before pushing, run the static checks: formatting, ShellCheck, Ruff, documentation links and whitespace. They run in the same container image as CI and need only podman or docker ([static checks](docs/static-checks.md)).

```sh
git fetch origin main
bash scripts/ci-local.sh
```

C and C++ follow `.clang-format` (C directories write `type *name`, C++ `Type& name`). The `clang-format` lane only reports; to format your changed lines, run the formatter script with clang-format 18, the version CI uses. A newer clang-format lays out the same code differently, so with [uv](https://docs.astral.sh/uv/) run it with the pinned version:

```sh
git fetch origin main
VELA_FORMAT_FROM_PATH=1 uv run --no-project --with clang-format==18.1.3 bash scripts/format-changed.sh origin/main
```

With clang-format-18 and git-clang-format-18 installed, `bash scripts/format-changed.sh origin/main` uses them directly.

For a PR targeting a release branch, fetch that branch and pass its remote-tracking ref (for example, `origin/release/0.x`). The script uses the same exclusions as CI. Add `--diff` to preview the changes.

Static Analysis runs the Clang Static Analyzer, cppcheck, Clazy and `qmllint` over every C, C++ and QML file, and holds the number of findings of each check to a ceiling in `scripts/ci-findings-ceilings.json`: a check above its ceiling fails the job, and so does one below it until the ceiling comes down. To reproduce a lane locally, build with Clang and `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`, then run `bash scripts/static-analysis.sh native|qt <build> <reports>`; see [CI lanes](docs/ci-lanes.md).

The functional and sharpness suites need a usable Vulkan 1.4 GPU and render node. On GitHub-hosted CI they can be marked **skipped**, which is not equivalent to a successful hardware test. For renderer or shell changes, run the relevant suites on real hardware if possible and report the GPU and driver used.

For a safe visual smoke test inside your current Wayland session:

```sh
sh scripts/run-nested.sh
```

Details: [testing](docs/testing.md), [configuration and diagnostics](docs/configuration.md), [known hardware coverage](docs/hardware.md).

Code quality integrations (coverage, automated area labels, SonarQube Cloud, DCO) are described in [docs/code-quality-integrations.md](docs/code-quality-integrations.md).

Lint all Python sources from the repository root before opening a PR:

```sh
uvx ruff==0.17.5 check .
```

Alternatively, install `ruff==0.17.5` with pip and run `ruff check .`.
The root [`ruff.toml`](ruff.toml) enables `E4`, `E7`, `E9`, `F` and pyupgrade
(`UP`) rules for Python 3.13+, including tests and the Python entry points
`packaging/vela-update-state` and `report/vela-report.in`. Generated build
trees and downloaded Arch packaging sources are excluded. The `ruff` lane of
the **Static checks** workflow runs the same check for every pull request and
pushes to `main` and release branches; the **Python tests** workflow runs the
CPU Python suites on the minimum supported Python 3.13. For the same results
as CI, use the exact Ruff version above. Review tools can use later patches
in the same minor series. When upgrading Ruff in CI, update the minimum in
`ruff.toml`, the pin in `.github/images/static/requirements.in` (then regenerate
`requirements.txt`) and the commands here together.

## Pull request checklist

- Explain what changed, why it changed, and how you tested it.
- Include precise reproduction steps or before/after evidence for bug fixes.
- Update documentation when dependencies, keyboard shortcuts, behavior or protocols change.
- Run tests appropriate to the modified subsystem. Distinguish **passed**, **skipped**, **not run** and **not applicable**.
- Do not include credentials, unreviewed diagnostic archives, personal paths or private logs in a PR.

## Developer Certificate of Origin

Each commit needs a sign-off using the [Developer Certificate of Origin](https://developercertificate.org/). The DCO GitHub App checks all non-exempt commits once the repository owner enables it:

```sh
git commit -s -m "Describe the change"
```

The sign-off certifies you have the right to contribute the work under the project's GPL-3.0-or-later license; it is distinct from GPG signing.

## Security-sensitive fixes

Do not publish exploitation details for a new vulnerability in an issue or PR before coordinating disclosure. See [SECURITY.md](SECURITY.md).
