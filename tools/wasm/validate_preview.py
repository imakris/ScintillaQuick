#!/usr/bin/env python3
"""Run the optional threadless source-preview regression in Chromium.

Build with SCINTILLAQUICK_BUILD_BROWSER_TESTS=ON, serve the build directory,
and pass the URL of scintillaquick_wasm_preview_test.html. The application
reports real C++ publication/cancellation assertions asynchronously.
"""

import argparse
import json
from pathlib import Path

from playwright.sync_api import sync_playwright


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("url")
    parser.add_argument("--chromium")
    parser.add_argument("--output", type=Path, default=Path("preview-validation"))
    parser.add_argument("--offline", action="store_true")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    report = {"url": args.url, "errors": [], "console": [], "requests": []}
    with sync_playwright() as playwright:
        launch = {"headless": True, "args": ["--no-sandbox", "--disable-dev-shm-usage",
                                             "--enable-unsafe-swiftshader"]}
        if args.chromium:
            launch["executable_path"] = args.chromium
        browser = playwright.chromium.launch(**launch)
        report["browser"] = browser.version
        report["rendering"] = "headless Chromium; SwiftShader software WebGL"
        context = browser.new_context(viewport={"width": 1000, "height": 700}, offline=args.offline)
        page = context.new_page()
        page.on("pageerror", lambda error: report["errors"].append(str(error)))
        page.on("console", lambda message: report["console"].append(
            {"type": message.type, "text": message.text}))
        page.on("request", lambda request: report["requests"].append(request.url))
        try:
            page.goto(args.url)
            page.wait_for_function("globalThis.previewTestResult !== undefined", timeout=90000)
            report["result"] = page.evaluate("globalThis.previewTestResult")
            page.screenshot(path=str(args.output / "preview.png"))
            assert report["result"]["ok"], report["result"]
            assert not report["errors"], report["errors"]
            assert not any(message["type"] == "error" for message in report["console"]), report["console"]
            if args.offline:
                assert not any(url.startswith(("http:", "https:", "ws:", "wss:"))
                               for url in report["requests"]), report["requests"]
            print(json.dumps(report["result"], indent=2))
        finally:
            (args.output / "preview.json").write_text(json.dumps(report, indent=2) + "\n")
            browser.close()


if __name__ == "__main__":
    main()
