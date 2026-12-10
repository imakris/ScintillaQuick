#!/usr/bin/env python3
"""Exercise the real editor through Chromium, checking C++ document contents.

Install Playwright separately. The demo bridge is example-only; keyboard,
mouse, clipboard and file controls use actual browser events.
"""

import argparse
import json
from pathlib import Path
import statistics
import time

from playwright.sync_api import sync_playwright


def validate(args):
    args.output.mkdir(parents=True, exist_ok=True)
    result = {"url": args.url, "checks": [], "console": [], "errors": [], "requests": []}
    with sync_playwright() as playwright:
        launch = {"headless": True, "args": ["--no-sandbox", "--disable-dev-shm-usage",
                                             "--enable-unsafe-swiftshader"]}
        if args.chromium:
            launch["executable_path"] = args.chromium
        browser = playwright.chromium.launch(**launch)
        result["browser"] = browser.version
        result["rendering"] = "headless Chromium; SwiftShader software WebGL"
        context = browser.new_context(viewport={"width": 1280, "height": 900},
                                      offline=args.offline,
                                      permissions=["clipboard-read", "clipboard-write"])
        page = context.new_page()
        page.on("console", lambda message: result["console"].append(
            {"type": message.type, "text": message.text}))
        page.on("pageerror", lambda error: result["errors"].append(str(error)))
        page.on("request", lambda request: result["requests"].append(request.url))
        page.on("dialog", lambda dialog: dialog.accept())
        started = time.monotonic()
        page.goto(args.url)
        page.wait_for_function("window.editorDemoReady === true", timeout=90000)
        result["ready_ms"] = (time.monotonic() - started) * 1000
        result["has_chrome_object"] = page.evaluate("typeof window.chrome !== 'undefined'")

        def command(action, **values):
            return page.evaluate("request => editorDemo.command(request)", {"action": action, **values})

        def frames():
            page.evaluate("() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve)))")

        def text():
            return command("text")["text"]

        def load(value, filename="fixture.txt"):
            command("load", text=value, filename=filename)
            frames()
            page.evaluate("focusEditor()")

        def checked(name, evidence=None):
            result["checks"].append({"name": name, "evidence": evidence})
            print("PASS", name, flush=True)

        def combo(name):
            return command("combo", name=name)

        def over_combo(name):
            control = combo(name)
            screen = page.locator("#screen").bounding_box()
            x, y = screen["x"] + control["x"], screen["y"] + control["y"]
            page.mouse.move(x, y)
            frames()
            return x, y

        def choose(name, index):
            page.mouse.click(*over_combo(name))
            frames()
            assert combo(name)["down"], combo(name)
            page.keyboard.press("Home")
            for _ in range(index):
                page.keyboard.press("ArrowDown")
            assert combo(name)["highlightedIndex"] == index, combo(name)
            page.keyboard.press("Enter")
            frames()
            assert not combo(name)["down"] and combo(name)["currentIndex"] == index, combo(name)

        try:
            assert command("state")["component"] == "ScintillaQuick C++ / Qt Quick"
            presentation = command("presentation")
            default_family = presentation["fontFamily"]
            assert default_family == "Ubuntu Sans Mono derivative vnm", presentation
            assert presentation["resolvedFontFamily"] == default_family, presentation
            assert presentation["resolvedFontPixelSize"] == 13, presentation
            assert presentation["findFontFamily"] == "Roboto Condensed", presentation
            assert presentation["findFontPixelSize"] == 14, presentation
            assert page.evaluate("document.fonts.check('14px \"Logonomic UI\"')")
            assert "Logonomic UI" in page.locator("body").evaluate("node => getComputedStyle(node).fontFamily")
            checked("Logonomic fonts resolve in the editor, Find panel and HTML controls", presentation)
            assert not page.locator("select").count()
            for name in ("font", "sample", "size"):
                over_combo(name)
                assert combo(name)["hovered"] and not combo(name)["down"], combo(name)
                assert command("state")["focused"]
                page.mouse.move(10, 10)
                frames()
                assert not combo(name)["hovered"]
            checked("closed Qt selectors follow hover and preserve source focus")
            initial = text()
            page.mouse.click(*over_combo("font"))
            frames()
            page.keyboard.press("ArrowUp")
            page.keyboard.press("Escape")
            frames()
            assert not combo("font")["down"] and command("state")["focused"]
            assert combo("font")["displayText"] == default_family and text() == initial
            over_combo("size")
            for delta, size in ((-120, 12), (120, 13)):
                page.mouse.wheel(0, delta)
                page.wait_for_function("s => editorDemo.command({action:'state'}).fontPixelSize === s",
                                       arg=size, timeout=5000)
                assert command("state")["focused"] and not combo("size")["down"]
            checked("Escape cancels an open combo and wheel steps change the closed size control")
            for index, lexer in enumerate(["cpp", "python", "json", "cmake", "rust", "null"]):
                choose("sample", index)
                value = command("text")
                assert value["lexer"] == lexer, value
                styles = command("styles", positions=list(range(min(value["bytes"], 160))))["styles"]
                assert (any(style != 0 for style in styles) if index < 5 else all(style == 0 for style in styles))
            checked("five syntax languages and plain text", {"lexers": ["cpp", "python", "json", "cmake", "rust", "null"]})

            load("")
            page.keyboard.type("alpha")
            assert text() == "alpha"
            page.keyboard.press("Backspace")
            assert text() == "alph"
            page.keyboard.press("Control+z")
            assert text() == "alpha"
            page.keyboard.press("Control+y")
            assert text() == "alph"
            checked("typing, backspace, keyboard undo and redo")

            load("alpha\nbeta\ngamma\n")
            page.keyboard.press("Control+Home")
            page.keyboard.press("Shift+End")
            assert command("selected")["selected"] == "alpha"
            page.keyboard.press("Control+Shift+End")
            assert command("selected")["selected"] == "alpha\nbeta\ngamma\n"
            page.keyboard.press("ArrowLeft")
            assert command("state")["caret"] == 0
            page.keyboard.press("Delete")
            assert text() == "lpha\nbeta\ngamma\n"
            checked("cursor movement, single-line and multiline keyboard selection, delete")

            load("first second\nthird fourth\n")
            start = command("point", position=0)
            end = command("point", position=18)
            box = page.locator("#screen").bounding_box()
            page.mouse.move(box["x"] + start["x"] + 1, box["y"] + start["y"] + start["lineHeight"] / 2)
            page.mouse.down()
            page.mouse.move(box["x"] + end["x"] + 1, box["y"] + end["y"] + end["lineHeight"] / 2, steps=8)
            page.mouse.up()
            assert command("selected")["selected"] == "first second\nthird", command("selected")
            checked("mouse drag selects across source lines")

            load("hello\nworld\n")
            page.keyboard.press("Control+Home")
            page.keyboard.press("Tab")
            assert text() == "    hello\nworld\n"
            page.keyboard.press("Shift+Tab")
            assert text() == "hello\nworld\n"
            frames()
            page.keyboard.type("X")
            assert text() == "Xhello\nworld\n"
            checked("tab indentation and dedentation")

            load("")
            unicode_text = "café Ελληνικά 日本語 😀"
            page.keyboard.type(unicode_text)
            page.wait_for_function("expected => editorDemo.command({action:'text'}).text === expected", arg=unicode_text)
            assert text() == unicode_text, repr(text())
            page.keyboard.press("Backspace")
            assert text() == unicode_text[:-1]
            page.keyboard.press("Control+z")
            assert text() == unicode_text
            checked("browser text input preserves Unicode and UTF-8 character boundaries",
                    {"text": unicode_text, "bytes": command("state")["bytes"]})

            load("copy café\n")
            page.keyboard.press("Control+a")
            page.keyboard.press("Control+c")
            page.wait_for_timeout(100)
            copied = page.evaluate("navigator.clipboard.readText()")
            assert copied == "copy café\n", repr(copied)
            page.keyboard.press("Control+x")
            assert text() == ""
            page.keyboard.press("Control+v")
            page.wait_for_timeout(300)
            internal_shortcut = text() == "copy café\n"
            page.evaluate("navigator.clipboard.writeText('outside Ω 😀')")
            page.keyboard.press("Control+a")
            page.keyboard.press("Control+v")
            page.wait_for_timeout(300)
            external_shortcut = text() == "outside Ω 😀"
            result["clipboard_shortcuts"] = {"copy": True, "cut": True,
                "internal_paste": internal_shortcut, "external_paste": external_shortcut}
            assert internal_shortcut and external_shortcut, result["clipboard_shortcuts"]
            load("replace this selection")
            page.keyboard.press("Control+a")
            page.evaluate("navigator.clipboard.writeText('outside Ω 😀')")
            page.locator("#paste").click()
            page.wait_for_function("editorDemo.command({action:'text'}).text === 'outside Ω 😀'")
            command("undo")
            assert text() == "replace this selection"
            checked("system clipboard copy/cut and explicit browser paste with native undo",
                    result["clipboard_shortcuts"])

            load("keep this")
            page.keyboard.press("Control+a")
            page.evaluate("""async () => {
                const png = await new Promise(resolve => document.createElement('canvas').toBlob(resolve));
                await navigator.clipboard.write([new ClipboardItem({'image/png': png})]);
            }""")
            page.locator("#paste").click()
            page.wait_for_function("document.querySelector('#message').textContent.includes('no text')")
            assert command("selected")["selected"] == "keep this"
            assert not command("state")["modified"]
            assert page.evaluate("navigator.clipboard.read().then(data => data[0].types.includes('image/png'))")
            checked("non-text paste preserves the clipboard, selection and document")

            load("")
            cdp = context.new_cdp_session(page)
            cdp.send("Input.imeSetComposition", {"text": "に", "selectionStart": 1, "selectionEnd": 1})
            cdp.send("Input.imeSetComposition", {"text": "日本", "selectionStart": 2, "selectionEnd": 2})
            cdp.send("Input.insertText", {"text": "日本語"})
            assert text() == "日本語", repr(text())
            page.keyboard.press("Control+z")
            assert text() == ""
            checked("browser composition update, commit and undo",
                    "CDP composition events; OS IME candidate UI and cancellation are separate limitations")

            load("alpha beta alpha\n")
            page.locator("#find").click()
            frames()
            assert command("state")["findVisible"]
            page.keyboard.type("beta")
            page.keyboard.press("Enter")
            assert command("selected")["selected"] == "beta", command("selected")
            page.keyboard.press("Escape")
            page.keyboard.type("X")
            assert text() == "alpha X alpha\n"
            page.keyboard.press("Control+z")
            assert text() == "alpha beta alpha\n"
            replacement = command("replaceAll", text="alpha", replacement="Ω")
            assert replacement["replacements"] == 2
            assert text() == "Ω beta Ω\n"
            command("undo")
            assert text() == "alpha beta alpha\n"
            checked("native find panel, replacement contents and grouped replacement undo")

            load("alpha beta alpha\n")
            page.keyboard.press("Control+h")
            page.keyboard.press("Control+a")
            page.keyboard.type("alpha")
            page.keyboard.press("Enter")
            frames()
            # No frame or delay between keys. The browser must never move
            # focus to a sibling button before Qt gets the next key.
            page.keyboard.press("Tab")
            page.keyboard.press("Enter")
            page.keyboard.press("Escape")
            frames()
            assert not command("state")["findVisible"] and text() == "Ω beta alpha\n"
            page.keyboard.press("Control+z")
            assert text() == "alpha beta alpha\n"
            checked("immediate Tab, Enter and Escape replace once and keep keyboard focus")

            for replace in (False, True):
                load("alpha beta gamma\n")
                page.keyboard.press("Control+h")
                frames()
                if replace:
                    page.keyboard.press("Tab")
                    frames()
                box = page.locator("#screen").bounding_box()
                # Different locations keep these independent clicks out of
                # Scintilla's double-click interval even on fast hosts.
                position = 11 if replace else 6
                point = command("point", position=position)
                page.mouse.click(box["x"] + point["x"] + 1, box["y"] + point["y"] + point["lineHeight"] / 2)
                page.keyboard.type("X")
                assert text() == ("alpha beta Xgamma\n" if replace else "alpha Xbeta gamma\n")
                page.keyboard.press("Escape")
                assert not command("state")["findVisible"]
            checked("source clicks return text input from both Find and Replace fields")

            load("token other\ntoken\n", "words.cpp")
            point = command("point", position=2)
            x, y = box["x"] + point["x"], box["y"] + point["y"] + point["lineHeight"] / 2
            other = command("point", position=12)
            area = dict(x=box["x"] + other["x"], y=box["y"] + other["y"],
                        width=40, height=other["lineHeight"])
            plain = page.screenshot(clip=area)
            page.mouse.dblclick(x, y)
            frames()
            assert command("selected")["selected"] == "token"
            assert page.screenshot(clip=area) != plain
            page.keyboard.press("Escape")
            frames()
            assert page.screenshot(clip=area) == plain
            assert command("selected")["selected"] == "token"
            page.mouse.click(x, y, button="right")
            frames()
            # Delete is the sixth command in Scintilla's source popup.
            page.mouse.click(x + 50, y + 5 * 30 + 15)
            frames()
            assert text() == " other\ntoken\n"
            page.keyboard.press("Control+z")
            assert text() == "token other\ntoken\n"
            checked("double-click occurrences, Escape, native context menu Delete and undo")

            short_x = command("point", position=0)["x"]
            load("line\n" * 1000)
            assert command("point", position=0)["x"] > short_x
            load("short")
            assert command("point", position=0)["x"] == short_x
            checked("native line number margin grows and shrinks with digit count")

            endings = ["", "one", "one\n", "one\r\ntwo\r\n", "one\rtwo\r", "a\r\nb\nc\r"]
            for value in endings:
                load(value)
                assert text() == value
            checked("empty, final-newline, LF, CRLF, CR and mixed-ending document round trips")

            source = "// imported café\r\nconst int imported = 7;\r\n"
            page.locator("#file").set_input_files({"name": "imported.cpp", "mimeType": "text/plain",
                                                 "buffer": source.encode("utf-8")})
            page.wait_for_function("editorDemo.command({action:'state'}).filename === 'imported.cpp'")
            assert text() == source
            with page.expect_download() as downloaded:
                page.locator("#save").click()
            download = downloaded.value
            output = args.output / "downloaded-editor.cpp"
            download.save_as(output)
            assert output.read_bytes() == source.encode("utf-8")
            checked("browser file upload and byte-exact UTF-8/CRLF download")
            page.keyboard.press("Control+End")
            page.keyboard.type("X")
            # Check the HTML directly before any bridge call can refresh it.
            page.wait_for_function("document.querySelector('#document').textContent.includes('modified')")
            with page.expect_download() as shortcut:
                page.keyboard.press("Control+s")
            assert shortcut.value.suggested_filename == "imported.cpp"
            assert shortcut.value.path().read_bytes() == (source + "X").encode("utf-8")
            assert command("state")["modified"]
            page.keyboard.press("Control+z")
            assert not command("state")["modified"]
            checked("native change notifications, Ctrl+S export and retained unsaved-change guard")

            page.locator("#theme").click()
            frames()
            assert not command("state")["dark"]
            page.screenshot(path=str(args.output / "editor-light.png"))
            default_line_height = command("point", position=10)["lineHeight"]
            choose("size", 4)
            point = command("point", position=10)
            assert point["lineHeight"] > default_line_height, point
            assert command("presentation")["resolvedFontPixelSize"] == 18
            choose("size", 2)
            assert text() == source and not command("state")["modified"]
            page.locator("#theme").click()
            page.set_viewport_size({"width": 960, "height": 700})
            frames()
            assert command("state")["width"] == 960
            page.set_viewport_size({"width": 1280, "height": 900})
            frames()
            checked("light/dark themes, font size and responsive window resizing")

            font_file = Path(__file__).resolve().parents[2] / "fonts/Cousine/Cousine-Regular.ttf"
            page.locator("#fontfile").set_input_files(font_file)
            page.wait_for_function("editorDemo.command({action:'combo', name:'font'}).displayText === 'Cousine'")
            assert combo("font")["displayText"] in command("fonts")["fonts"]
            page.keyboard.press("Control+End")
            page.keyboard.type("X")
            assert text() == source + "X"
            page.keyboard.press("Control+z")
            assert text() == source
            choose("font", command("fonts")["fonts"].index(default_family))
            assert combo("font")["displayText"] == default_family and command("state")["focused"]
            checked("local TrueType font loading, Qt font selection and return to source")

            choose("sample", 0)
            sample = text().encode("utf-8")
            before = command("point", position=len(sample))
            box = page.locator("#screen").bounding_box()
            code_x = box["x"] + command("point", position=0)["x"]
            # Read the real CSS cursor set by Qt's WebAssembly platform.
            window = page.locator(".qt-window").first
            row = command("point", position=sample.index(b"int main"))
            row_y = box["y"] + row["y"] + row["lineHeight"] / 2
            def expect_cursor(x, expected):
                page.mouse.move(x, row_y)
                frames()
                cursor = window.evaluate("el => getComputedStyle(el).cursor")
                assert cursor == expected, (x, cursor, expected)

            expect_cursor(code_x + 90, "text")
            page.mouse.click(code_x + 90, row_y)
            saved = command("state")
            expect_cursor(code_x - 25, "default")
            expect_cursor(code_x - 9, "default")
            expect_cursor(code_x + 90, "text")
            after = command("state")
            assert all(after[key] == saved[key] for key in ("anchor", "caret", "revision", "focused"))
            page.mouse.click(code_x - 9, row_y)
            expect_cursor(code_x + 90, "text")
            page.mouse.click(code_x - 9, row_y)
            expect_cursor(code_x + 90, "text")
            checked("hover changes cursor between numbers, fold markers and source before and after clicks")
            # A stale frame can report correct line positions while still
            # displaying the old marker and text. Check both painted regions.
            for header in (b"int main()", b"for (int"):
                point = command("point", position=sample.index(header))
                top, height = box["y"] + point["y"], point["lineHeight"]
                marker = dict(x=code_x - 16, y=top, width=15, height=height)
                body = dict(x=code_x + 1, y=top + height, width=360, height=height)
                minus = page.screenshot(clip=marker)
                expanded = page.screenshot(clip=body)
                page.mouse.click(code_x - 9, top + height / 2)
                frames()
                assert command("point", position=len(sample))["y"] < before["y"], header
                assert page.screenshot(clip=marker) != minus, ("stale minus", header)
                assert page.screenshot(clip=body) != expanded, ("stale expanded text", header)
                page.mouse.click(code_x - 9, top + height / 2)
                frames()
                assert command("point", position=len(sample))["y"] == before["y"], header
                assert page.screenshot(clip=marker) == minus, ("stale plus", header)
                assert page.screenshot(clip=body) == expanded, ("stale collapsed text", header)
                assert text().encode("utf-8") == sample and not command("state")["modified"]
            checked("outer and nested gutter clicks repaint plus/minus markers and source rows")

            page.locator("#fold").click()
            frames()
            after = command("point", position=len(text().encode("utf-8")))
            assert after["y"] < before["y"], (before, after)
            page.locator("#unfold").click()
            frames()
            checked("lexer folding and unfolding change displayed rows")

            # Qt coalesces range notifications outside the resize callback.
            # Wait for the actual geometry rather than a fixed number of frames.
            def wait_for_bars(vertical, horizontal):
                page.wait_for_function("""([vertical, horizontal]) => {
                    const state = editorDemo.command({action:'state'});
                    const box = document.getElementById('screen');
                    return (state.width < box.clientWidth) === vertical &&
                           (state.top + state.height < box.clientHeight) === horizontal &&
                           (state.verticalMax > 0) === vertical &&
                           (state.horizontalMax > 0) === horizontal;
                }""", arg=[vertical, horizontal], timeout=5000)

            box = page.locator("#screen").bounding_box()
            assert page.locator("input[type=range]").count() == 0
            load("int outer() {\n" + "    work();\n" * 32 + "}\n" + "// after\n" * 90, "outer.cpp")
            wait_for_bars(True, False)
            # The right edge of the preview contains the viewport highlight
            # but no source glyphs. Its height must follow the hidden lines.
            edge = dict(x=box["x"] + box["width"] - 4, y=box["y"], width=3, height=box["height"])
            expanded = page.screenshot(clip=edge)
            point = command("point", position=0)
            for opening in (False, True):
                page.mouse.click(box["x"] + point["x"] - 9, box["y"] + point["y"] + point["lineHeight"] / 2)
                frames()
                assert command("state")["firstVisibleLine"] == 0
                assert (page.screenshot(clip=edge) == expanded) == opening
            checked("folding updates the preview even with a stationary top row")

            load("x" * 10000 + "\n" + "line\n" * 200)
            wait_for_bars(True, True)
            state = command("state")
            bottom = box["y"] + (state["top"] + state["height"] + box["height"]) / 2
            page.mouse.move(box["x"] + 6, bottom)
            page.mouse.down()
            page.mouse.move(box["x"] + state["width"] / 2, bottom, steps=10)
            page.mouse.up()
            frames()
            assert command("state")["xOffset"] > 100
            page.locator("#wrap").check()
            wait_for_bars(True, False)
            state = command("state")
            assert state["xOffset"] == 0, state
            page.locator("#wrap").uncheck()
            wait_for_bars(True, True)
            page.mouse.move(box["x"] + 400, box["y"] + 200)
            page.mouse.wheel(0, 800)
            page.wait_for_function("editorDemo.command({action:'state'}).firstVisibleLine > 0")
            checked("native horizontal drag, wheel and wrapping on a 10,000-character line")

            load("line of text\n" * 900)
            command("select", anchor=9, caret=2)
            wait_for_bars(True, False)
            state = command("state")
            preview_x = box["x"] + (state["width"] + box["width"]) / 2
            page.mouse.click(preview_x, box["y"] + box["height"] * .4)
            frames()
            clicked = command("state")["firstVisibleLine"]
            assert 0 < clicked < state["verticalMax"]
            page.mouse.down()
            page.mouse.move(preview_x, box["y"] + box["height"] * .7, steps=10)
            page.mouse.up()
            frames()
            dragged = command("state")["firstVisibleLine"]
            assert dragged > clicked
            page.mouse.wheel(0, -400)
            page.wait_for_function("row => editorDemo.command({action:'state'}).firstVisibleLine < row",
                                   arg=dragged)
            state = command("state")
            assert (state["anchor"], state["caret"], state["modified"]) == (9, 2, False), state
            page.mouse.click(preview_x, box["y"] + state["top"] + 40, button="right")
            frames()
            assert command("state")["firstVisibleLine"] == state["firstVisibleLine"]
            page.keyboard.press("Escape")
            load("short")
            wait_for_bars(False, False)
            checked("source preview click, drag, wheel, right-click, selection retention and auto-hide")

            timings = {}
            started = time.monotonic()
            value = command("large", lines=20000)
            frames()
            timings["load_and_two_frames_ms"] = (time.monotonic() - started) * 1000
            timings["lines"] = value["lines"]
            timings["utf8_bytes"] = value["bytes"]
            page.evaluate("focusEditor()")
            page.keyboard.press("Control+End")
            samples = []
            for _ in range(20):
                begin = time.monotonic()
                page.keyboard.type("x")
                frames()
                samples.append((time.monotonic() - begin) * 1000)
            assert text().endswith("x" * 20)
            timings["typing_ms"] = {"median": statistics.median(samples), "max": max(samples),
                                    "samples": samples}
            timings["method"] = "Playwright keyboard IPC plus two animation frames; not physical display latency"
            result["performance"] = timings
            checked("20,000-line document edits and renders", timings)
            page.keyboard.press("Control+z")
            choose("sample", 0)
            page.screenshot(path=str(args.output / "editor-dark.png"))

            assert not result["errors"], result["errors"]
            assert not [entry for entry in result["console"] if entry["type"] == "error"], result["console"]
            assert not [entry for entry in result["console"] if "Binding loop" in entry["text"]]
            if args.offline:
                assert not [url for url in result["requests"] if url.startswith(("http:", "https:", "ws:", "wss:"))]
                checked("offline single HTML has no external runtime requests")

            hidpi = browser.new_context(viewport={"width": 1000, "height": 760}, device_scale_factor=2,
                                         offline=args.offline)
            high_page = hidpi.new_page()
            high_page.goto(args.url)
            high_page.wait_for_function("window.editorDemoReady === true", timeout=90000)
            high_page.screenshot(path=str(args.output / "editor-hidpi.png"))
            scale = high_page.locator("canvas").evaluate("canvas => canvas.width / canvas.getBoundingClientRect().width")
            assert scale == 2, scale
            checked("high-DPI canvas renders at device scale factor 2")
            hidpi.close()
            result["passed"] = True
        except Exception as error:
            result["passed"] = False
            result["failure"] = repr(error)
            result["failure_state"] = command("text")
            page.screenshot(path=str(args.output / "editor-failure.png"))
            raise
        finally:
            (args.output / "editor-validation.json").write_text(json.dumps(result, indent=2, ensure_ascii=False))
            browser.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", required=True, help="HTTP URL or absolute file:// URL")
    parser.add_argument("--chromium", help="Optional Chromium executable; otherwise use Playwright's browser")
    parser.add_argument("--output", type=Path, default=Path("browser-validation"))
    parser.add_argument("--offline", action="store_true", help="Disable network to validate a single HTML")
    validate(parser.parse_args())
