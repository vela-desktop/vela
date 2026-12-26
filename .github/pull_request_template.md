<!-- Thanks for contributing. Keep the PR focused; see CONTRIBUTING.md. -->

## What and why

<!-- The problem, and what this change does about it. Link the issue. -->

<!-- For a fix, say whether it affects the current Beta and how badly.
     Maintainers label important fixes backport-0.<minor> during review. -->

## How it was tested

<!-- Tests added or run. For renderer, compositor or shell changes, the GPU
     and driver used, or why the GPU suites don't apply. -->

## Checklist

- [ ] Commits are signed off (`git commit -s`, DCO).
- [ ] The static checks pass (`bash scripts/ci-local.sh`): formatting, ShellCheck, Ruff, documentation links and whitespace.
- [ ] Tests cover the change, or the PR says why they can't.
- [ ] GPU-affecting: the full AMD and NVIDIA GPU suites passed on the exact candidate commit ([policy](https://github.com/vela-desktop/vela/blob/main/docs/ci-quality.md#gpu-ci-policy)).
- [ ] User-visible: a line under "Unreleased" in `CHANGELOG.md`.
- [ ] Docs updated where behavior changed.
