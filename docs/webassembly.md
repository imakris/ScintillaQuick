# ScintillaQuick in a browser

ScintillaQuick builds as a static C++ library with Qt for WebAssembly. The
editor, Scintilla document and undo engine, Qt Quick scene graph, find/replace
panel, and optional Lexilla syntax companion are shared with desktop builds.
The browser example uses HTML for its surrounding file and action buttons.
Qt Quick owns the editing surface, fold margin, scroll controls and selectors.
The example's JSON/Embind bridge is not part of the installed component API.

## Toolchain

The validated configuration uses **Qt 6.12.1**, its **single-threaded** WebAssembly
kit, **Emscripten 5.0.5**, CMake, Ninja, and a Release build. Use a matching Qt host
kit for `moc`, `rcc`, and other build tools. Official package names are
`linux_gcc_64` for a Linux host and `wasm_singlethread` for the WebAssembly kit.
Qt's supported Emscripten version and installation instructions are in
[Qt for WebAssembly](https://doc.qt.io/qt-6.12/wasm.html).

After installing Qt, set `QT_HOST` and `QT_WASM` to the corresponding kit roots.
For example, an installer layout may use `Qt/6.12.1/gcc_64` and
`Qt/6.12.1/wasm_singlethread`. Activate the matching SDK:

```sh
git clone https://github.com/emscripten-core/emsdk.git
./emsdk/emsdk install 5.0.5
./emsdk/emsdk activate 5.0.5
. ./emsdk/emsdk_env.sh
em++ --version
```

No pthread workers, `SharedArrayBuffer`, cross-origin-isolation headers,
service worker, Asyncify, or Qt Widgets dependency is required by these demos.
The component also keeps the existing native threaded source-preview path.

## Build the standalone editor

From the ScintillaQuick checkout:

```sh
sh "$QT_WASM/bin/qt-cmake" -S . -B build-wasm -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DQT_HOST_PATH="$QT_HOST" \
  -DSCINTILLAQUICK_BUILD_BROWSER_DEMO=ON \
  -DSCINTILLAQUICK_BUILD_SYNTAX=ON \
  -DSCINTILLAQUICK_LEXILLA_LEXERS="CPP;Python;JSON;Cmake;Rust" \
  -DSCINTILLAQUICK_BUILD_TESTS=OFF
cmake --build build-wasm --parallel
```

The demo requires Qt Quick Controls 2 with the Basic style. The component
library itself has no new dependency. By default the demo uses Qt's stock
horizontal ScrollBar and the supplied `BasicScrollBar.qml` adapter. To bundle
the same horizontal control as Logonomic from a Framework checkout, add
`-DSCINTILLAQUICK_BROWSER_SCROLLBAR_QML="$FRAMEWORK/qml/text/EditorScrollBar.qml"`
at configure time. The file is embedded as a Qt resource.

For a host with additional native lexers, set
`SCINTILLAQUICK_BROWSER_TEXT_PROVIDER` to its CMake source directory. The
directory provides the `BrowserText` target and a `browser_text.h` header.
`browser_text::editor_base_palette(bool dark)` supplies QColor members
`foreground`, `background`, `margin_foreground` and `margin_background`.
`browser_text::configure_document_syntax(item, filename, dark)` applies
the host's normal syntax policy to the native editor. This opt-in hook needs
the Syntax companion. A standalone checkout builds without a host, and the
installed component and its dependencies are unchanged.

The example, font and size selectors use Qt Quick ComboBox controls.
Standalone builds use the Basic style. To embed an existing host control,
set `SCINTILLAQUICK_BROWSER_COMBO_PROVIDER` to a CMake file defining
`browser_add_combo(target)`. The function supplies `qrc:/editor/BrowserCombo.qml`,
a ComboBox with a writable `dark` property, plus the host's resources and
imports. The host control owns the closed hover appearance and popup delegates.
The editor returns keyboard focus to the previous field after the list closes.

The shared editor tracks pointer entry and movement independently of keyboard
focus. The existing Scintilla margin geometry and per-margin cursor determine
the pointer shape. Host hover handlers can still specialize individual rows.
The browser tests inspect Qt's actual CSS cursor after moving from text to
the line numbers and folding strip and back, including after a fold click.

The matching raw-CMake configuration uses:

```sh
cmake -S . -B build-wasm -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$QT_WASM/lib/cmake/Qt6/qt.toolchain.cmake" \
  -DQT_CHAINLOAD_TOOLCHAIN_FILE="$EMSDK/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" \
  -DQT_HOST_PATH="$QT_HOST" \
  -DSCINTILLAQUICK_BUILD_BROWSER_DEMO=ON \
  -DSCINTILLAQUICK_BUILD_SYNTAX=ON \
  -DSCINTILLAQUICK_LEXILLA_LEXERS="CPP;Python;JSON;Cmake;Rust"
```

The output includes `scintillaquick_browser_editor.js`,
`scintillaquick_browser_editor.wasm`, and `qtloader.js`. Generate the interactive
shell, then serve these files together:

```sh
python3 tools/wasm/package_wasm_demo.py \
  --build-dir build-wasm --app-name scintillaquick_browser_editor \
  --shell examples/browser_editor/shell.html \
  --output build-wasm/editor.html --title "ScintillaQuick Browser Editor" \
  --external
python3 -m http.server 8000 --directory build-wasm
```

Open `http://localhost:8000/editor.html`. A normal static web server is
sufficient. Use HTTPS for a deployed site; browser clipboard permissions still
apply. The packaging script accepts `--notices path/to/THIRD_PARTY_NOTICES.txt`
to include the notices for the exact binary being distributed.

### A single HTML file that opens from disk

Omit `--external` to embed the runtime, Qt loader and compressed WebAssembly:

```sh
python3 tools/wasm/package_wasm_demo.py \
  --build-dir build-wasm --app-name scintillaquick_browser_editor \
  --shell examples/browser_editor/shell.html \
  --output scintillaquick_editor.html --title "ScintillaQuick Browser Editor"
```

Open that file directly in Chrome. It needs no server or network request.
The shell expands gzip data with the browser's `DecompressionStream` API and
passes the resulting `wasmBinary` to Qt's loader. The HTML has Base64 overhead;
its size is reported separately from compressed deployment files. The ordinary
web form is better suited to HTTP Brotli compression and browser caching.

The demo opens UTF-8 files through a browser file picker. **Download** and
**Ctrl+S** export a copy. Browsers can block or cancel a download, so the
document stays modified and replacement still needs confirmation. The demo
does not persist documents across a reload. Line endings and the final-newline
state are preserved by the editor's
file round trip. Logonomic's Ubuntu Sans Mono derivative vnm and Roboto Condensed
Regular fonts are embedded. The font control lists
available Qt fonts; **Load font** adds a local TTF/OTF with
`QFontDatabase::addApplicationFontFromData` for additional script coverage.

### Logonomic appearance

The normal source editor uses Ubuntu Sans Mono derivative vnm at **13 pixels**;
Find/Replace and the surrounding HTML controls use Roboto Condensed at **14
pixels**. The font-size control uses pixels. The HTML `FontFace` is loaded from
the same embedded Qt resource, so offline and HTTP packages need no separate
font request or duplicate font payload. Exact font bytes, hashes and licenses
are recorded in [fonts/Logonomic](../fonts/Logonomic/README.md).

The dark editor background is `#1f1f1f`, foreground `#e6e6e6`, gutter
`#252526` and line numbers `#8a8a8a`. Selection and caret-line backgrounds use
the same `QColor::lighter(170)` and `lighter(132)` calculations as Logonomic.
Both folding-margin colors and all seven folder-marker colors are explicitly
themed, avoiding Scintilla's light default stripe and black/white marker boxes.
The shell and Find panel use the corresponding Framework dark/light tokens.
The shared syntax helper already supplies Logonomic's token colors and is
unchanged.

Reference source snapshots:

- [Logonomic](https://github.com/Varinomics/logonomic/tree/0c2954ff5ca33621700c8799ce05dc15692bcd19).
- Framework [editor palette](https://github.com/Varinomics/vnm_framework/blob/3463531ee246898a4f50b366afb617fe1265c7f7/cpp/text/vnm_text_editor_palette.h),
  [font and editor state](https://github.com/Varinomics/vnm_framework/blob/3463531ee246898a4f50b366afb617fe1265c7f7/cpp/text/vnm_text_document_item.cpp),
  [UI theme](https://github.com/Varinomics/vnm_framework/blob/3463531ee246898a4f50b366afb617fe1265c7f7/qml/theme/VNM_Globals.qml)
  and [Find panel bindings](https://github.com/Varinomics/vnm_framework/blob/3463531ee246898a4f50b366afb617fe1265c7f7/qml/text/VNM_TextDocumentPanel.qml).

The startup examples use characters covered by the bundled font. CJK is not
bundled; load an appropriate local font for it. The Unicode content and
composition tests still exercise Japanese characters and emoji.

### Native scrolling and folding

Open a long source file or choose **20,000 lines**. The right edge uses
`ScintillaQuick_source_preview`, the same C++ item that Logonomic uses.
Click or drag to center a source line, or use the wheel over the preview.
Right-click to switch between **Detailed view** and **Compact view**.
Scintilla maps document lines to display rows so that folded and wrapped
lines land in the right place. Navigation preserves the caret and selection.
The preview disappears when the document fits. The horizontal control appears
when needed and disappears when wrapping is on.

Click the minus or plus beside a fold header to collapse or reopen it.
Scintilla handles automatic clicks internally. The shared Qt Quick item
refreshes both the cached rows and the markers after that click. The preview
also tracks scroll range changes when the first visible row stays fixed.

The line-number margin uses the component's automatic measurement. Double-click
a word to highlight whole-word occurrences in the source and preview, including
in compact mode. Escape clears the highlights. Right-click in the text for
Scintilla's context commands. The Qt menu receives its labels, enabled states
and command IDs directly from the editor. Text and save-point signals refresh
the HTML status and undo controls once per frame when needed.

### Minimal editor and core-only comparison

The existing `scintillaquick_minimal_editor` example also uses Qt's WebAssembly
executable finalization and an embedded regular font when cross-compiled:

```sh
sh "$QT_WASM/bin/qt-cmake" -S . -B build-minimal -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DQT_HOST_PATH="$QT_HOST" \
  -DSCINTILLAQUICK_BUILD_EXAMPLES=ON -DSCINTILLAQUICK_BUILD_TESTS=OFF
cmake --build build-minimal --parallel
```

To measure the same interactive demo without Lexilla, configure a separate
directory with `SCINTILLAQUICK_BUILD_BROWSER_DEMO=ON` and
`SCINTILLAQUICK_BUILD_SYNTAX=OFF`. Its editing functions remain available;
source samples are plain text.

## Embed the component

Existing public targets are unchanged:

```cmake
add_subdirectory(path/to/ScintillaQuick)
scintillaquick_add_syntax() # optional
qt_add_executable(my_browser_app main.cpp)
target_link_libraries(my_browser_app PRIVATE
    ScintillaQuick::ScintillaQuick ScintillaQuick::Syntax)
```

`Lexilla::Lexilla` remains independently available. An installed package can be
used through `find_package(ScintillaQuick CONFIG REQUIRED)` as on desktop. For
the Qt WebAssembly toolchain, pass the installation prefix through
`-DQT_ADDITIONAL_PACKAGES_PREFIX_PATH=/path/to/install`, so it participates in
Qt's cross-compilation package roots. The package and application must use the
same Qt/Emscripten ABI. If the parent
supplies the targets, no duplicate editor or lexer implementation is created.
No dependency on Logonomic or `vnm_framework` is introduced.

The source-preview raster worker uses its existing queued, bounded pipeline
on the GUI event loop when `QT_CONFIG(thread)` is false. Native builds keep
their existing worker thread. ScintillaQuick's surface does not advertise
thread-safe font measurement, so Scintilla's layout path already uses one
thread. Its `thread_local` render cache does not require worker creation.

On wasm32, `ptrdiff_t` is `long` even though both `long` and `int` are 32-bit.
The build sets Scintilla's existing `PTRDIFF_DOESNT_ALIAS_INT` switch for the
required `RunStyles` template instantiations. No editing-engine fork or
replacement renderer is added for the browser.

Browser interaction tests also exposed two shared Find-panel focus cases:
closing a field retained descendant focus, and synchronizing a hidden search
value reused a setter that takes focus. Both are fixed in the common component,
with a native window-routing regression. Public text setters retain their
existing focus behavior. The HTML demo restores browser text-input focus after
its controls through Qt's public `QInputMethod::show()` API.

### Using the vnm_merge port

Build the companion `Varinomics/vnm_merge` browser branch with this checkout:

```sh
sh "$QT_WASM/bin/qt-cmake" -S ../vnm_merge -B ../build-merge-wasm -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DQT_HOST_PATH="$QT_HOST" \
  -DFETCHCONTENT_SOURCE_DIR_SCINTILLAQUICK="$PWD" \
  -DSCINTILLAQUICK_LEXILLA_LEXERS="CPP;Python;JSON;Cmake;Rust" \
  -DVNM_MERGE_BUILD_BROWSER_DEMO=ON \
  -DVNM_MERGE_BUILD_TESTING=OFF -DBUILD_TESTING=OFF
cmake --build ../build-merge-wasm --parallel
```

The two pull requests must be reviewed together. Until the ScintillaQuick port
is merged, use its exact PR commit or this source override when validating the
merge port. The component implementations remain in their own repositories.

## Validation

### Native Release

On Linux, install the normal Qt development dependencies, including OpenGL,
XKB and fontconfig development packages, then:

```sh
cmake -S . -B build-native -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$QT_HOST" \
  -DSCINTILLAQUICK_BUILD_EXAMPLES=ON \
  -DSCINTILLAQUICK_BUILD_SYNTAX=ON \
  -DSCINTILLAQUICK_BUILD_TESTS=ON
cmake --build build-native --parallel
ctest --test-dir build-native --output-on-failure \
  -E "scintillaquick_visual_regression_test|scintillaquick_embedded_benchmark"
```

That exclusion matches Linux CI: the image baselines are a Windows native-QPA
oracle. The RHI preview check may explicitly skip without an offscreen GPU
context; the software renderer and raster tests must still pass.

### Real browser

Install Python Playwright, supply a full Chrome/Chromium executable, then run:

```sh
python3 -m pip install playwright
python3 tools/wasm/validate_editor.py \
  --url "file://$PWD/scintillaquick_editor.html" \
  --chromium /path/to/chrome --offline --output browser-validation
```

The runner checks actual keyboard and mouse events against C++ document text,
all five syntax companions, selection, clipboard, undo/redo, native find and
replace, file upload/download, line endings, painted fold markers and rows
after actual margin clicks, wrapping, scrollbar drags, wheel navigation,
font size, resizing, high DPI and a 20,000-line document. It records browser
console messages, exact assertions, requests, screenshots and timings. Its
timings include automation and software rendering and are not a physical
desktop-browser latency benchmark.

Use the HTTP URL instead of `file://` and omit `--offline` to validate the
ordinary deployment. The asynchronous source-preview regression is separate:

```sh
sh "$QT_WASM/bin/qt-cmake" -S . -B build-preview-test -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DQT_HOST_PATH="$QT_HOST" \
  -DSCINTILLAQUICK_BUILD_BROWSER_TESTS=ON
cmake --build build-preview-test --target scintillaquick_wasm_preview_test --parallel
python3 -m http.server 8001 --directory build-preview-test
python3 tools/wasm/validate_preview.py \
  http://localhost:8001/scintillaquick_wasm_preview_test.html \
  --chromium /path/to/chrome --output preview-validation
```

This verifies publication through multiple queued chunks, replacement while a
chunk is pending, destruction with another chunk queued, and recovery through
a newly created preview. Native tests are disabled by default only when
cross-compiling; they are not silently run as host executables.

## Footprint methodology

Use a minimal C++ application with the same Qt kit, fonts, Release flags,
Qt Quick Controls Basic style and plugin selection for the baseline. Compare
it with the same editor demo built without syntax, with selected syntax, and
with `ALL` lexers. A bare `QQuickWindow` baseline would also count the cost of
the controls and style as part of the editor.

```sh
python3 tools/wasm/measure_wasm.py \
  build-wasm/scintillaquick_browser_editor.wasm \
  build-wasm/scintillaquick_browser_editor.js \
  build-wasm/qtloader.js scintillaquick_editor.html \
  --output sizes.json
```

The script reports byte counts, SHA-256, gzip level 9, Brotli level 11, and Wasm
sections. It uses Python Brotli if available, otherwise Node's standard zlib
implementation. Normal Release output already strips custom/debug sections
and discards unreachable code. The text-only demo excludes automatic
image-format and icon-engine plugins; the component leaves plugin decisions to
its embedding application. Native defaults are unchanged.

The official Qt archive contains precompiled Wasm objects. Application/component
LTO is possible, but whole-Qt LTO needs a Qt source build. Separate standalone
applications each carry Qt; a common Logonomic WebAssembly link can share Qt,
ScintillaQuick, Lexilla and font resources once. Do not add the independent
standalone file sizes to estimate that combined application.

## Remaining platform differences

- Browser clipboard access depends on browser permission and user gestures.
  The Paste button passes text to `paste_text`, which uses the existing native
  paste operation without replacing rich content in the system clipboard.
  An empty result or a changed destination leaves the selection intact.
  Qt 6.12.1 can listen on the canvas even when the browser targets its sibling
  input. Both text demos opt into `textInput` in the shared packager. It relays
  an unhandled paste to Qt with the same clipboard data and ignores non-text
  transfers. Qt still performs the edit. The runner requires internal and
  external Ctrl+V and separately checks the toolbar action. Check full desktop
  browsers as well as Chrome headless-shell when changing the Qt kit.
- Unicode byte preservation does not imply every script is present in the
  embedded font. Load an appropriate font for scripts outside its coverage.
  Complete fallback/complex-script rendering is not established by the
  successful UTF-8 content and font-loading checks.
- Browser composition events use the existing Qt input-method path. A desktop
  OS IME's candidate window and keyboard layouts still require manual testing
  on the intended platforms. CDP composition updates, commit and undo are tested.
  Qt 6.12.1 can skip the first preedit after a handled navigation key, and its
  WebAssembly composition-end callback commits the current preedit even when
  Chromium reports an empty cancellation. These are upstream platform-path
  limitations; the native editor's composition-cancellation tests still pass.
  Relevant Qt sources are
  [qwasmwindow.cpp](https://github.com/qt/qtbase/blob/v6.12.1/src/plugins/platforms/wasm/qwasmwindow.cpp)
  and [qwasminputcontext.cpp](https://github.com/qt/qtbase/blob/v6.12.1/src/plugins/platforms/wasm/qwasminputcontext.cpp).
- Existing complex-script/RTL limitations in [limitations.md](limitations.md)
  remain applicable. Mobile/touch behavior and browsers other than the recorded
  Chromium version are not established by these tests.
- File selection and download replace unrestricted filesystem access in the
  example. The embedding application decides its own file/storage policy.

Generated binaries, screenshots and measurement outputs belong in release or
validation artifacts, not in this source repository.
