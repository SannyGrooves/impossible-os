# Changelog

Versions are semantic: a major release may change the API, a minor one adds to it, a patch fixes behaviour, and before 1.0.0 a minor release may still change the API. The version is `version` in `project.json`, built into `IMPOSSIBLE_SDK_VERSION` and `im_version()` in `include/impossible/base.h`. Each change a program can see is listed under the version that ships it.

## 0.1.0 (not released)

No version has been released. What `main` has so far:

- The kit: start-up, memory, text, files, console, one window.
- Tiers 0 to 6 and the import check.
- The pinned toolchain, on Windows and in WSL, and proofs on Windows.
- Impossible UI: WinUI's theme values, the drawing core and the button, compared with real WinUI.
- New programs (`new_app.py`), building them with a pinned SDK (`app_build.py`) and contributing from them (`contribute.py`).
- The identity.
- The documentation at sdk.impossibleos.co, made from the code.
- `im_version()` and `IMPOSSIBLE_SDK_VERSION`.
- `im_write` keeps its temporary file open until it is published and renames it through that handle, so no other program can replace, delete or write it by name first; a temporary file a stopped writer left behind no longer blocks the name. Tier 0 gains `SetFileInformationByHandle` for it.
