// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.

#include <scintillaquick/scintillaquick_item.h>
#ifdef SCINTILLAQUICK_DEMO_SYNTAX
#include <scintillaquick/scintillaquick_syntax.h>
#endif
#include "scintillaquick_window_binding.h"

#include <QFontDatabase>
#include <QClipboard>
#include <QGuiApplication>
#include <QInputMethod>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickWindow>
#include <QTimer>
#include <algorithm>

#ifdef Q_OS_WASM
#include <emscripten/bind.h>
#endif

namespace {

ScintillaQuick_item* editor = nullptr;
QString filename = QStringLiteral("hello.cpp");
bool dark = true;

const QStringList names = {"hello.cpp", "hello.py", "settings.json", "CMakeLists.txt",
                          "hello.rs", "notes.txt"};
const QStringList samples = {
    QString::fromUtf8("// Unicode source: café, Ελληνικά, 日本語, 😀\n#include <iostream>\n\n"
        "int main() {\n    const auto message = \"Hello from ScintillaQuick\";\n"
        "    for (int i = 0; i < 3; ++i) {\n        std::cout << message << '\\n';\n    }\n"
        "    return 0;\n}\n"),
    QString::fromUtf8("# Python: café, Ελληνικά, 日本語, 😀\nfrom pathlib import Path\n\n"
        "def greet(name: str) -> str:\n    return f\"Hello, {name}!\"\n\n"
        "for name in [\"ScintillaQuick\", \"browser\"]:\n    print(greet(name))\n"),
    QString::fromUtf8("{\n  \"editor\": \"ScintillaQuick\",\n  \"nativeEngine\": true,\n"
        "  \"languages\": [\"C++\", \"Python\", \"JSON\", \"CMake\", \"Rust\"],\n"
        "  \"unicode\": \"café Ελληνικά 日本語 😀\",\n  \"version\": 1\n}\n"),
    QStringLiteral("# One common C++ component on desktop and browser\ncmake_minimum_required(VERSION 3.24)\n"
        "project(Example LANGUAGES CXX)\nfind_package(ScintillaQuick CONFIG REQUIRED)\n"
        "qt_add_executable(example main.cpp)\ntarget_link_libraries(example PRIVATE ScintillaQuick::ScintillaQuick)\n"),
    QStringLiteral("// Rust example\nfn main() {\n    let names = [\"ScintillaQuick\", \"WebAssembly\"];\n"
        "    for name in names {\n        println!(\"Hello, {}!\", name);\n    }\n}\n"),
    QString::fromUtf8("Plain text keeps working without a lexer.\n\n"
        "Try typing, selecting, undoing, scrolling, and the find/replace panel.\n"
        "Unicode: café — Ελληνικά — 日本語 — 😀\n")
};

void apply_presentation()
{
    const QColor foreground(dark ? "#e2e8f0" : "#172b4d");
    const QColor background(dark ? "#141b29" : "#ffffff");
    const QColor gutter(dark ? "#1c2638" : "#edf2f7");
    editor->send(SCI_STYLESETFORE, STYLE_DEFAULT, scintillaquick::rgb_from_color(foreground));
    editor->send(SCI_STYLESETBACK, STYLE_DEFAULT, scintillaquick::rgb_from_color(background));
    editor->send(SCI_STYLECLEARALL);
    editor->send(SCI_STYLESETFORE, STYLE_LINENUMBER,
        scintillaquick::rgb_from_color(QColor(dark ? "#8798b3" : "#596b84")));
    editor->send(SCI_STYLESETBACK, STYLE_LINENUMBER, scintillaquick::rgb_from_color(gutter));
    editor->send(SCI_SETCARETFORE, scintillaquick::rgb_from_color(foreground));
    editor->send(SCI_SETCARETLINEVISIBLE, 1);
    editor->send(SCI_SETCARETLINEBACK,
        scintillaquick::rgb_from_color(QColor(dark ? "#202c42" : "#f1f6fc")));
    editor->send(SCI_SETSELBACK, 1,
        scintillaquick::rgb_from_color(QColor(dark ? "#36577e" : "#bdd8f5")));
    editor->send(SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
    editor->send(SCI_SETMARGINWIDTHN, 0, 62);
    editor->send(SCI_SETMARGINTYPEN, 1, SC_MARGIN_SYMBOL);
    editor->send(SCI_SETMARGINMASKN, 1, SC_MASK_FOLDERS);
    editor->send(SCI_SETMARGINSENSITIVEN, 1, 1);
    editor->send(SCI_SETMARGINWIDTHN, 1, 16);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDER, SC_MARK_BOXPLUS);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEROPEN, SC_MARK_BOXMINUS);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERSUB, SC_MARK_VLINE);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERTAIL, SC_MARK_LCORNER);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEREND, SC_MARK_BOXPLUSCONNECTED);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEROPENMID, SC_MARK_BOXMINUSCONNECTED);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERMIDTAIL, SC_MARK_TCORNER);
    editor->send(SCI_SETAUTOMATICFOLD, SC_AUTOMATICFOLD_SHOW | SC_AUTOMATICFOLD_CLICK | SC_AUTOMATICFOLD_CHANGE);
    editor->setFindPanelFont(QFont(QStringLiteral("Cousine"), 11));
    editor->setFindPanelBackgroundColor(gutter);
    editor->setFindPanelForegroundColor(foreground);
    editor->setFindPanelFieldBackgroundColor(background);
    editor->setFindPanelFieldForegroundColor(foreground);
    editor->setFindPanelSelectionBackgroundColor(QColor("#36577e"));
#ifdef SCINTILLAQUICK_DEMO_SYNTAX
    scintillaquick::configure_default_syntax(*editor, filename, dark);
    editor->send(SCI_SETPROPERTY, reinterpret_cast<uptr_t>("fold"), reinterpret_cast<sptr_t>("1"));
#endif
}

QJsonObject state(bool include_text = false)
{
    QJsonObject result {
        {"component", "ScintillaQuick C++ / Qt Quick"}, {"filename", filename},
        {"bytes", static_cast<int>(editor->send(SCI_GETLENGTH))},
        {"lines", static_cast<int>(editor->send(SCI_GETLINECOUNT))},
        {"anchor", static_cast<int>(editor->send(SCI_GETANCHOR))},
        {"caret", static_cast<int>(editor->send(SCI_GETCURRENTPOS))},
        {"firstVisibleLine", static_cast<int>(editor->send(SCI_GETFIRSTVISIBLELINE))},
        {"xOffset", static_cast<int>(editor->send(SCI_GETXOFFSET))},
        {"canUndo", editor->send(SCI_CANUNDO) != 0},
        {"canRedo", editor->send(SCI_CANREDO) != 0},
        {"modified", editor->send(SCI_GETMODIFY) != 0},
        {"findVisible", editor->findPanelVisible()}, {"focused", editor->hasActiveFocus()},
        {"width", editor->width()}, {"height", editor->height()},
        {"verticalMax", editor->vertical_scroll_max()},
        {"horizontalMax", editor->horizontal_scroll_max()},
        {"dark", dark}
    };
#ifdef SCINTILLAQUICK_DEMO_SYNTAX
    result["syntax"] = true;
#else
    result["syntax"] = false;
#endif
    char language[128] = {};
    editor->send(SCI_GETLEXERLANGUAGE, 0, reinterpret_cast<sptr_t>(language));
    result["lexer"] = QString::fromUtf8(language);
    if (include_text) result["text"] = editor->property("text").toString();
    return result;
}

// The bridge belongs to this example. All editing, searching, rendering and
// lexing stay in the same public C++ component used by desktop applications.
std::string command(const std::string& json)
{
    if (!editor) return R"({"error":"Editor has not started"})";
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(QByteArray::fromStdString(json), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return R"({"error":"Expected a JSON object"})";
    const auto input = document.object();
    const QString action = input.value("action").toString();
    QJsonObject extra;
    if (action == "load" || action == "sample" || action == "large") {
        QString text;
        if (action == "sample") {
            const int index = std::clamp(input.value("index").toInt(), 0, int(names.size()) - 1);
            filename = names[index];
            text = samples[index];
        } else if (action == "large") {
            const int lines = std::clamp(input.value("lines").toInt(20000), 1, 100000);
            filename = QStringLiteral("large.cpp");
            text.reserve(lines * 80);
            for (int line = 0; line < lines; ++line)
                text += QStringLiteral("const int value_%1 = %1; // source line %1, Unicode: café\n").arg(line);
        } else {
            filename = input.value("filename").toString("untitled.txt");
            text = input.value("text").toString();
        }
        if (text.contains(QChar::Null))
            return R"({"error":"This text demo does not load files containing NUL bytes"})";
        editor->set_text_deferred_styling(text);
        editor->send(SCI_EMPTYUNDOBUFFER);
        editor->send(SCI_SETSAVEPOINT);
        editor->send(SCI_SETEOLMODE, text.contains("\r\n") ? SC_EOL_CRLF
            : text.contains('\r') ? SC_EOL_CR : SC_EOL_LF);
        apply_presentation();
        editor->send(SCI_COLOURISE, 0, -1);
        editor->forceActiveFocus();
    } else if (action == "theme") {
        dark = input.value("dark").toBool();
        apply_presentation();
    } else if (action == "font") {
        editor->setProperty("font", QFont(input.value("family").toString("Cousine"),
            std::clamp(input.value("size").toInt(12), 8, 32)));
        apply_presentation();
    } else if (action == "wrap") {
        editor->send(SCI_SETWRAPMODE, input.value("enabled").toBool() ? SC_WRAP_WORD : SC_WRAP_NONE);
    } else if (action == "undo") {
        editor->send(SCI_UNDO);
    } else if (action == "redo") {
        editor->send(SCI_REDO);
    } else if (action == "copy") {
        editor->send(SCI_COPY);
    } else if (action == "cut") {
        editor->send(SCI_CUT);
    } else if (action == "paste") {
        // The HTML button obtains clipboard permission asynchronously. Feed
        // the resulting text through the ordinary Qt/Scintilla paste path so
        // EOL conversion, selection replacement and undo remain native.
        QGuiApplication::clipboard()->setText(input.value("text").toString());
        editor->send(SCI_PASTE);
    } else if (action == "select") {
        editor->send(SCI_SETSEL, input.value("anchor").toInt(), input.value("caret").toInt());
    } else if (action == "focus") {
        editor->forceActiveFocus();
        // HTML controls can own DOM focus while Qt still considers this item
        // active. Ask Qt to focus its browser text input again through the
        // public input-method API, including when item focus did not change.
        QGuiApplication::inputMethod()->show();
    } else if (action == "savePoint") {
        editor->send(SCI_SETSAVEPOINT);
    } else if (action == "fonts") {
        extra["fonts"] = QJsonArray::fromStringList(QFontDatabase::families());
    } else if (action == "loadFont") {
        const auto bytes = QByteArray::fromBase64(input.value("data").toString().toLatin1());
        const int id = QFontDatabase::addApplicationFontFromData(bytes);
        const auto families = QFontDatabase::applicationFontFamilies(id);
        if (id < 0 || families.isEmpty()) extra["error"] = "Could not load this font";
        else {
            editor->setProperty("font", QFont(families.first(), input.value("size").toInt(12)));
            apply_presentation();
            extra["family"] = families.first();
            extra["fonts"] = QJsonArray::fromStringList(QFontDatabase::families());
        }
    } else if (action == "point") {
        const int position = input.value("position").toInt();
        extra["x"] = static_cast<int>(editor->send(SCI_POINTXFROMPOSITION, 0, position));
        extra["y"] = static_cast<int>(editor->send(SCI_POINTYFROMPOSITION, 0, position));
        extra["lineHeight"] = static_cast<int>(editor->send(SCI_TEXTHEIGHT, 0));
    } else if (action == "scroll") {
        editor->scrollVertical(input.value("vertical").toInt());
        editor->scrollHorizontal(input.value("horizontal").toInt());
    } else if (action == "fold") {
        editor->send(SCI_FOLDALL, input.value("expanded").toBool() ? SC_FOLDACTION_EXPAND : SC_FOLDACTION_CONTRACT);
    } else if (action == "findPanel") {
        if (input.value("replace").toBool()) editor->showFindReplace();
        else editor->showFind();
    } else if (action == "find" || action == "replaceAll") {
        editor->setFindText(input.value("text").toString());
        editor->setFindOptions(input.value("options").toInt());
        if (action == "replaceAll") {
            editor->setReplacementText(input.value("replacement").toString());
            extra["replacements"] = editor->replaceAll();
        } else extra["found"] = editor->findNext();
    } else if (action == "styles") {
        editor->send(SCI_COLOURISE, 0, -1);
        QJsonArray styles;
        for (const auto& position : input.value("positions").toArray())
            styles.append(static_cast<int>(editor->send(SCI_GETSTYLEAT, position.toInt())));
        extra["styles"] = styles;
    } else if (action == "selected") {
        const int length = static_cast<int>(editor->send(SCI_GETSELTEXT));
        QByteArray selected(length + 1, '\0');
        editor->send(SCI_GETSELTEXT, 0, reinterpret_cast<sptr_t>(selected.data()));
        extra["selected"] = QString::fromUtf8(selected.constData(), length);
    } else if (action != "state" && action != "text") {
        extra["error"] = "Unknown demo action";
    }
    auto result = state(action == "text");
    for (auto it = extra.begin(); it != extra.end(); ++it) result[it.key()] = it.value();
    return QJsonDocument(result).toJson(QJsonDocument::Compact).toStdString();
}

} // namespace

#ifdef Q_OS_WASM
EMSCRIPTEN_BINDINGS(scintillaquick_browser_demo) {
    emscripten::function("editorCommand", &command);
}
#endif

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    if (QFontDatabase::addApplicationFont(":/fonts/Cousine/Cousine-Regular.ttf") < 0)
        qFatal("Cannot load the demo font");
    QQuickWindow window;
    window.setTitle(QStringLiteral("ScintillaQuick Browser Editor"));
    window.resize(1100, 720);
    window.setColor(QColor("#141b29"));
    ScintillaQuick_item item;
    editor = &item;
    scintillaquick::examples::bind_item_to_window(item, window);
    item.setProperty("font", QFont(QStringLiteral("Cousine"), 12));
    item.send(SCI_SETCODEPAGE, SC_CP_UTF8);
    item.send(SCI_SETTABWIDTH, 4);
    item.send(SCI_SETINDENT, 4);
    item.send(SCI_SETUSETABS, 0);
    item.send(SCI_SETWRAPMODE, SC_WRAP_NONE);
    command(R"({"action":"sample","index":0})");
    window.show();
    item.forceActiveFocus();
    return app.exec();
}
