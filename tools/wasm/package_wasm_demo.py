#!/usr/bin/env python3
"""Package a single-threaded Qt WebAssembly demo for offline or normal web use.

The shell contains @BOOTSTRAP@ and may contain @TITLE@ and @NOTICES@.
After the bootstrap it calls loadQtDemo({screen, status, onLoaded}), with
screen/status DOM elements. Default IDs are "screen" and "status".
No third-party JavaScript decompressor is needed: current browsers provide
DecompressionStream. The generated offline HTML never fetches runtime files.
"""

import argparse
import base64
import gzip
import html
import json
from pathlib import Path
import re


def encoded_file(path):
    return base64.b64encode(gzip.compress(path.read_bytes(), compresslevel=9, mtime=0)).decode('ascii')


def make_bootstrap(build_dir, app_name, external):
    if external:
        scripts = (f'<script src="{app_name}.js"></script>\n'
                   '<script src="qtloader.js"></script>\n')
        helpers = ''
        preparation = ''
        wasm_option = ''
    else:
        scripts = '\n'.join(
            f'<script id="{element}" type="application/octet-stream" data-compression="gzip">'
            f'{encoded_file(build_dir / filename)}</script>'
            for element, filename in [('qt-loader', 'qtloader.js'), ('app-runtime', app_name + '.js'),
                                      ('app-wasm', app_name + '.wasm')]) + '\n'
        helpers = '''async function decodePayload(id) {
    const element = document.getElementById(id);
    const binary = atob(element.textContent);
    const bytes = new Uint8Array(binary.length);
    element.remove();
    for (let index = 0; index < binary.length; ++index)
        bytes[index] = binary.charCodeAt(index);
    const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('gzip'));
    return new Uint8Array(await new Response(stream).arrayBuffer());
}
async function loadEmbeddedScript(id) {
    const script = document.createElement('script');
    script.textContent = new TextDecoder().decode(await decodePayload(id));
    document.head.appendChild(script);
    script.remove();
}
'''
        preparation = "        await loadEmbeddedScript('app-runtime');\n        await loadEmbeddedScript('qt-loader');\n"
        wasm_option = "            wasmBinary: await decodePayload('app-wasm'),\n"
    entry = json.dumps(app_name + '_entry')
    # Both text demos use the same Qt platform input window. Keep the browser
    # event bridge opt-in so non-editor applications keep Qt's file handling.
    return scripts + '<script>\n' + helpers + '''function connectQtTextInput(screen) {
    // Qt owns indentation and focus changes between Find and Replace fields.
    // Prevent a second, browser-driven traversal without consuming the key.
    screen.addEventListener('keydown', event => {
        if (event.key === 'Tab' && !event.ctrlKey && !event.altKey && !event.metaKey &&
            !event.isComposing && event.composedPath()[0]?.matches?.('input.qt-window-input-element'))
            event.preventDefault();
    }, true);
    screen.addEventListener('paste', event => {
        // An image-only paste can otherwise become a temporary file URL.
        if (event.clipboardData && !event.clipboardData.getData('text/plain')) {
            event.preventDefault();
            event.stopPropagation();
        }
    }, true);
    window.addEventListener('paste', event => {
        // Qt 6.12 sometimes listens on the canvas while the browser delivers
        // paste to the sibling input. Let Qt's document handler run first.
        if (event.defaultPrevented || !event.clipboardData || !screen.contains(event.target)) return;
        const input = event.composedPath()[0];
        if (!(input instanceof HTMLInputElement)) return;
        const canvas = input.parentElement?.querySelector('canvas');
        if (canvas && !canvas.dispatchEvent(new ClipboardEvent('paste', {
            cancelable: true, clipboardData: event.clipboardData
        }))) event.preventDefault();
    });
}
''' + f'''window.loadQtDemo = async function(options = {{}}) {{
    const screen = options.screen || document.getElementById('screen');
    const status = options.status || document.getElementById('status');
    try {{
{preparation}        window.qtApplication = await qtLoad({{
{wasm_option}            qt: {{
                entryFunction: window[{entry}],
                containerElements: [screen],
                onLoaded: () => {{ status.hidden = true; }},
                onExit: exitData => {{
                    status.textContent = exitData.crashed ? 'The application could not run.' : 'Application closed.';
                    status.hidden = false;
                    if (exitData.crashed) console.error(exitData.text);
                }}
            }}
        }});
        if (options.textInput) connectQtTextInput(screen);
        if (options.onLoaded) options.onLoaded(window.qtApplication);
        return window.qtApplication;
    }} catch (error) {{
        status.textContent = 'The application could not start.';
        status.hidden = false;
        console.error(error);
        throw error;
    }}
}};
</script>'''


def package_demo(build_dir, app_name, shell, output, title, notices=None, external=False):
    if not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', app_name):
        raise ValueError('app-name must be a C/JavaScript identifier')
    template = shell.read_text(encoding='utf-8')
    if '@BOOTSTRAP@' not in template:
        raise ValueError('shell must contain @BOOTSTRAP@')
    for filename in ['qtloader.js', app_name + '.js', app_name + '.wasm']:
        if not (build_dir / filename).is_file():
            raise FileNotFoundError(build_dir / filename)
    template = template.replace('@TITLE@', html.escape(title))
    template = template.replace('@NOTICES@', html.escape(notices.read_text(encoding='utf-8')) if notices else '')
    template = template.replace('@BOOTSTRAP@', make_bootstrap(build_dir, app_name, external))
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(template, encoding='utf-8', newline='\n')
    return output.stat().st_size


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--app-name', required=True)
    parser.add_argument('--shell', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--title', default='Qt Quick WebAssembly')
    parser.add_argument('--notices', type=Path)
    parser.add_argument('--external', action='store_true', help='Reference the normal JS and Wasm deployment files')
    args = parser.parse_args()
    size = package_demo(args.build_dir, args.app_name, args.shell, args.output, args.title, args.notices, args.external)
    print(f'Created {args.output} ({size:,} bytes)')


if __name__ == '__main__':
    main()
