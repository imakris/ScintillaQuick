// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.

#include <scintillaquick/scintillaquick_item.h>
#include <scintillaquick/scintillaquick_occurrences.h>
#include <scintillaquick/scintillaquick_source_preview.h>
#ifdef SCINTILLAQUICK_DEMO_HOST_TEXT
#include <browser_text.h>
#elif defined(SCINTILLAQUICK_DEMO_SYNTAX)
#include <scintillaquick/scintillaquick_syntax.h>
#endif

#include <QFontDatabase>
#include <QFontInfo>
#include <QFile>
#include <QGuiApplication>
#include <QInputMethod>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QQuickView>
#include <QQuickStyle>
#include <algorithm>

#ifdef Q_OS_WASM
#include <emscripten/bind.h>
#include <emscripten.h>
#endif

namespace {

// Match the desktop host's two document actions. ScintillaQuick handles the
// rest of the key map, including Find, selection, indentation and undo.
class BrowserEditor : public ScintillaQuick_item
{
    Q_OBJECT

public:
    using ScintillaQuick_item::ScintillaQuick_item;
    ScintillaQuick_occurrences occurrences{this};

    Q_INVOKABLE void chooseFont(const QString& family, int size);
    Q_INVOKABLE void requestExample(int index)
    {
#ifdef Q_OS_WASM
        // Reuse the browser's unsaved-document confirmation after the
        // ComboBox has finished dispatching the activation.
        EM_ASM({
            const index = $0;
            queueMicrotask(() => window.editorDemo.openSample(index));
        }, index);
#else
        Q_UNUSED(index)
#endif
    }

protected:
    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier &&
            !findPanelVisible() && !input_method_composing() && occurrences.active()) {
            occurrences.clear();
            event->accept();
            return;
        }
#ifdef Q_OS_WASM
        if (event->matches(QKeySequence::Save)) {
            event->accept();
            EM_ASM({ if (window.editorDemo) queueMicrotask(window.editorDemo.download); });
            return;
        }
#endif
        ScintillaQuick_item::keyPressEvent(event);
    }
};

BrowserEditor* editor = nullptr;
ScintillaQuick_source_preview* overview = nullptr;
QString filename = QStringLiteral("hello.cpp");
bool dark = true;
QString mono_family;
QString ui_family;
constexpr int editor_pixel_size = 13;
constexpr int ui_pixel_size = 14;
constexpr auto mono_font_resource = ":/fonts/Logonomic/UbuntuSansMonoDerivativeVnm-Regular.ttf";
constexpr auto ui_font_resource = ":/fonts/Logonomic/RobotoCondensed-Regular.ttf";

QFont pixel_font(const QString& family, int pixels, bool monospace = false)
{
    QFont font(family);
    font.setPixelSize(pixels);
    if (monospace) {
        font.setStyleHint(QFont::Monospace, QFont::PreferMatch);
        font.setStyleStrategy(QFont::PreferQuality);
        font.setHintingPreference(QFont::PreferFullHinting);
    }
    return font;
}

QString register_font(const char* resource)
{
    const int id = QFontDatabase::addApplicationFont(QString::fromLatin1(resource));
    const auto families = QFontDatabase::applicationFontFamilies(id);
    if (id < 0 || families.isEmpty()) qFatal("Cannot load the demo font: %s", resource);
    return families.first();
}

const QStringList names = {"hello.cpp", "hello.py", "settings.json", "CMakeLists.txt",
                          "hello.rs", "notes.txt"};
const QStringList samples = {
    QString::fromUtf8("// Unicode source: café, Ελληνικά\n#include <iostream>\n\n"
        "int main() {\n    const auto message = \"Hello from ScintillaQuick\";\n"
        "    for (int i = 0; i < 3; ++i) {\n        std::cout << message << '\\n';\n    }\n"
        "    return 0;\n}\n"),
    QString::fromUtf8("# Python: café, Ελληνικά\nfrom pathlib import Path\n\n"
        "def greet(name: str) -> str:\n    return f\"Hello, {name}!\"\n\n"
        "for name in [\"ScintillaQuick\", \"browser\"]:\n    print(greet(name))\n"),
    QString::fromUtf8("{\n  \"editor\": \"ScintillaQuick\",\n  \"nativeEngine\": true,\n"
        "  \"languages\": [\"C++\", \"Python\", \"JSON\", \"CMake\", \"Rust\"],\n"
        "  \"unicode\": \"café Ελληνικά\",\n  \"version\": 1\n}\n"),
    QStringLiteral("# One common C++ component on desktop and browser\ncmake_minimum_required(VERSION 3.24)\n"
        "project(Example LANGUAGES CXX)\nfind_package(ScintillaQuick CONFIG REQUIRED)\n"
        "qt_add_executable(example main.cpp)\ntarget_link_libraries(example PRIVATE ScintillaQuick::ScintillaQuick)\n"),
    QStringLiteral("// Rust example\nfn main() {\n    let names = [\"ScintillaQuick\", \"WebAssembly\"];\n"
        "    for name in names {\n        println!(\"Hello, {}!\", name);\n    }\n}\n"),
    QString::fromUtf8("Plain text keeps working without a lexer.\n\n"
        "Try typing, selecting, undoing, scrolling, and the find/replace panel.\n"
        "Unicode: café — Ελληνικά\n"
        "Load a local font for scripts outside the bundled font's coverage.\n")
};

void apply_presentation()
{
    // Match Logonomic's normal source editor and its framework UI tokens.
    // The source references and exact font provenance are in docs/webassembly.md.
#ifdef SCINTILLAQUICK_DEMO_HOST_TEXT
    const auto palette = browser_text::editor_base_palette(dark);
    const QColor foreground = palette.foreground;
    const QColor background = palette.background;
    const QColor gutter = palette.margin_background;
    const QColor gutter_foreground = palette.margin_foreground;
#else
    const QColor foreground(dark ? "#e6e6e6" : "#202020");
    const QColor background(dark ? "#1f1f1f" : "#ffffff");
    const QColor gutter(dark ? "#252526" : "#f0f0f0");
    const QColor gutter_foreground(dark ? "#8a8a8a" : "#606060");
#endif
    editor->window()->setColor(background);
    const QColor selection = dark ? background.lighter(170) : background.darker(124);
    editor->send(SCI_STYLESETFORE, STYLE_DEFAULT, scintillaquick::rgb_from_color(foreground));
    editor->send(SCI_STYLESETBACK, STYLE_DEFAULT, scintillaquick::rgb_from_color(background));
    editor->send(SCI_STYLECLEARALL);
    editor->send(SCI_STYLESETFORE, STYLE_LINENUMBER,
        scintillaquick::rgb_from_color(gutter_foreground));
    editor->send(SCI_STYLESETBACK, STYLE_LINENUMBER, scintillaquick::rgb_from_color(gutter));
    editor->send(SCI_SETCARETFORE, scintillaquick::rgb_from_color(foreground));
    editor->send(SCI_SETCARETLINEVISIBLE, 1);
    editor->send(SCI_SETCARETLINEVISIBLEALWAYS, 1);
    editor->send(SCI_SETCARETLINEBACK,
        scintillaquick::rgb_from_color(dark ? background.lighter(132) : background.darker(116)));
    editor->send(SCI_SETSELBACK, 1, scintillaquick::rgb_from_color(selection));
    editor->send(SCI_SETSELFORE, 1, scintillaquick::rgb_from_color(foreground));
    editor->send(SCI_SETWHITESPACEFORE, 1, scintillaquick::rgb_from_color(gutter_foreground));
    editor->send(SCI_SETWHITESPACEBACK, 1, scintillaquick::rgb_from_color(background));
    editor->send(SCI_STYLESETFORE, STYLE_INDENTGUIDE, scintillaquick::rgb_from_color(gutter_foreground));
    ScintillaQuick_occurrences::configure_view(editor, overview->occurrence_color());
    editor->send(SCI_SETMARGINTYPEN, 1, SC_MARGIN_SYMBOL);
    editor->send(SCI_SETMARGINMASKN, 1, SC_MASK_FOLDERS);
    editor->send(SCI_SETMARGINSENSITIVEN, 1, 1);
    editor->send(SCI_SETMARGINWIDTHN, 1, 16);
    // Both colors must be set: Scintilla otherwise paints the folding strip
    // with its platform-default light checkerboard even in a dark editor.
    editor->send(SCI_SETFOLDMARGINCOLOUR, 1, scintillaquick::rgb_from_color(gutter));
    editor->send(SCI_SETFOLDMARGINHICOLOUR, 1, scintillaquick::rgb_from_color(gutter));
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDER, SC_MARK_BOXPLUS);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEROPEN, SC_MARK_BOXMINUS);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERSUB, SC_MARK_VLINE);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERTAIL, SC_MARK_LCORNER);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEREND, SC_MARK_BOXPLUSCONNECTED);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEROPENMID, SC_MARK_BOXMINUSCONNECTED);
    editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERMIDTAIL, SC_MARK_TCORNER);
    for (int marker = SC_MARKNUM_FOLDEREND; marker <= SC_MARKNUM_FOLDEROPEN; ++marker) {
        // For box markers, fore is the fill and back draws the outline/glyph.
        editor->send(SCI_MARKERSETFORE, marker, scintillaquick::rgb_from_color(gutter));
        editor->send(SCI_MARKERSETBACK, marker, scintillaquick::rgb_from_color(gutter_foreground));
        editor->send(SCI_MARKERSETBACKSELECTED, marker, scintillaquick::rgb_from_color(foreground));
    }
    editor->send(SCI_SETAUTOMATICFOLD, SC_AUTOMATICFOLD_SHOW | SC_AUTOMATICFOLD_CLICK | SC_AUTOMATICFOLD_CHANGE);
    const QColor ui_foreground(dark ? "#e6e6e6" : "#000000");
    editor->setFindPanelFont(pixel_font(ui_family, ui_pixel_size));
    editor->setFindPanelBackgroundColor(QColor(dark ? "#292929" : "#bdc0c3"));
    editor->setFindPanelForegroundColor(ui_foreground);
    editor->setFindPanelFieldBackgroundColor(QColor(dark ? "#202020" : "#e1e7ea"));
    editor->setFindPanelFieldForegroundColor(ui_foreground);
    editor->setFindPanelBorderColor(dark ? QColor("#353535").lighter(120) : QColor("#dadada").darker(105));
    editor->setFindPanelButtonHoverColor(QColor(dark ? "#505050" : "#dadaef"));
    editor->setFindPanelDisabledForegroundColor(QColor(dark ? "#858585" : "#808080"));
    editor->setFindPanelSelectionBackgroundColor(QColor(dark ? "#707070" : "#6a7fad"));
    editor->setFindPanelSelectionForegroundColor(QColor(dark ? "#e6e6e6" : "#ffffff"));
#ifdef SCINTILLAQUICK_DEMO_SYNTAX
#ifdef SCINTILLAQUICK_DEMO_HOST_TEXT
    browser_text::configure_document_syntax(*editor, filename, dark);
#else
    scintillaquick::configure_default_syntax(*editor, filename, dark);
#endif
    const auto fold = reinterpret_cast<uptr_t>("fold");
    if (!editor->send(SCI_GETPROPERTYINT, fold)) {
        editor->send(SCI_SETPROPERTY, fold, reinterpret_cast<sptr_t>("1"));
        editor->send(SCI_COLOURISE, 0, -1);
    }
#endif
    overview->refresh_style();
}

void BrowserEditor::chooseFont(const QString& family, int size)
{
    setProperty("font", pixel_font(family, std::clamp(size, 8, 32), true));
    apply_presentation();
}

QStringList editor_fonts()
{
    auto families = QFontDatabase::families();
    // A host may load an icon font for the controls.
    families.removeIf([](const QString& family) { return family.startsWith("Font Awesome "); });
    return families;
}

QJsonObject state(bool include_text = false)
{
    const QFont font = editor->property("font").value<QFont>();
    QJsonObject result {
        {"component", "ScintillaQuick C++ / Qt Quick"}, {"filename", filename},
        {"bytes", static_cast<int>(editor->send(SCI_GETLENGTH))},
        {"revision", static_cast<qint64>(editor->native_content_revision())},
        {"lines", static_cast<int>(editor->send(SCI_GETLINECOUNT))},
        {"anchor", static_cast<int>(editor->send(SCI_GETANCHOR))},
        {"caret", static_cast<int>(editor->send(SCI_GETCURRENTPOS))},
        {"firstVisibleLine", static_cast<int>(editor->send(SCI_GETFIRSTVISIBLELINE))},
        {"xOffset", static_cast<int>(editor->send(SCI_GETXOFFSET))},
        {"canUndo", editor->send(SCI_CANUNDO) != 0},
        {"canRedo", editor->send(SCI_CANREDO) != 0},
        {"modified", editor->send(SCI_GETMODIFY) != 0},
        {"findVisible", editor->findPanelVisible()}, {"focused", editor->hasActiveFocus()},
        {"width", editor->width()}, {"height", editor->height()}, {"top", editor->y()},
        {"verticalMax", editor->vertical_scroll_max()},
        {"horizontalMax", editor->horizontal_scroll_max()},
        {"dark", dark}, {"fontFamily", font.family()}, {"fontPixelSize", font.pixelSize()}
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
        QString name;
        if (action == "sample") {
            const int index = std::clamp(input.value("index").toInt(), 0, int(names.size()) - 1);
            name = names[index];
            text = samples[index];
        } else if (action == "large") {
            const int lines = std::clamp(input.value("lines").toInt(20000), 1, 100000);
            name = QStringLiteral("large.cpp");
            text.reserve(lines * 80);
            for (int line = 0; line < lines; ++line)
                text += QStringLiteral("const int value_%1 = %1; // source line %1, Unicode: café\n").arg(line);
        } else {
            name = input.value("filename").toString("untitled.txt");
            text = input.value("text").toString();
        }
        if (text.contains(QChar::Null))
            return R"({"error":"This text demo does not load files containing NUL bytes"})";
        filename = name;
        editor->parentItem()->setProperty("exampleIndex", action == "sample" ? names.indexOf(name) : -1);
        editor->set_text_deferred_styling(text);
        editor->send(SCI_EMPTYUNDOBUFFER);
        editor->send(SCI_SETSAVEPOINT);
        editor->send(SCI_SETEOLMODE, text.contains("\r\n") ? SC_EOL_CRLF
            : text.contains('\r') ? SC_EOL_CR : SC_EOL_LF);
        apply_presentation();
        editor->forceActiveFocus();
    } else if (action == "theme") {
        dark = input.value("dark").toBool();
        editor->parentItem()->setProperty("dark", dark);
        apply_presentation();
    } else if (action == "font") {
        editor->chooseFont(input.value("family").toString(mono_family),
            input.value("size").toInt(editor_pixel_size));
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
        editor->paste_text(input.value("text").toString());
    } else if (action == "select") {
        editor->send(SCI_SETSEL, input.value("anchor").toInt(), input.value("caret").toInt());
    } else if (action == "focus") {
        editor->forceActiveFocus();
        // HTML controls can own DOM focus while Qt still considers this item
        // active. Ask Qt to focus its browser text input again through the
        // public input-method API, including when item focus did not change.
        QGuiApplication::inputMethod()->show();
    } else if (action == "fonts") {
        extra["fonts"] = QJsonArray::fromStringList(editor_fonts());
    } else if (action == "combo") {
        // Report the actual Qt geometry for pointer-driven browser tests.
        if (auto* control = editor->parentItem()->findChild<QQuickItem*>(input.value("name").toString())) {
            const auto rect = control->mapRectToScene(control->boundingRect());
            extra["x"] = rect.center().x();
            extra["y"] = rect.center().y();
            extra["controlWidth"] = rect.width();
            for (const char* property : {"currentIndex", "highlightedIndex", "displayText", "hovered", "down"})
                extra[property] = QJsonValue::fromVariant(control->property(property));
        }
    } else if (action == "presentation") {
        const QFontInfo source_font(editor->property("font").value<QFont>());
        const QFontInfo find_font(editor->findPanelFont());
        extra["resolvedFontFamily"] = source_font.family();
        extra["resolvedFontPixelSize"] = source_font.pixelSize();
        extra["findFontFamily"] = find_font.family();
        extra["findFontPixelSize"] = find_font.pixelSize();
    } else if (action == "uiFont") {
        // Reuse the embedded Qt font for HTML controls; no second font asset
        // or network request is needed by either packaging mode.
        QFile font(QString::fromLatin1(ui_font_resource));
        if (!font.open(QIODevice::ReadOnly)) extra["error"] = "Could not read the UI font";
        else {
            extra["family"] = ui_family;
            extra["data"] = QString::fromLatin1(font.readAll().toBase64());
        }
    } else if (action == "loadFont") {
        const auto bytes = QByteArray::fromBase64(input.value("data").toString().toLatin1());
        const int id = QFontDatabase::addApplicationFontFromData(bytes);
        const auto families = QFontDatabase::applicationFontFamilies(id);
        if (id < 0 || families.isEmpty()) extra["error"] = "Could not load this font";
        else {
            editor->parentItem()->setProperty("fontFamilies", editor_fonts());
            editor->chooseFont(families.first(),
                input.value("size").toInt(editor->property("font").value<QFont>().pixelSize()));
            extra["family"] = families.first();
            extra["fonts"] = QJsonArray::fromStringList(editor_fonts());
        }
    } else if (action == "point") {
        const int position = input.value("position").toInt();
        extra["x"] = static_cast<int>(editor->send(SCI_POINTXFROMPOSITION, 0, position));
        extra["y"] = editor->y() + editor->send(SCI_POINTYFROMPOSITION, 0, position);
        extra["lineHeight"] = static_cast<int>(editor->send(SCI_TEXTHEIGHT, 0));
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
    mono_family = register_font(mono_font_resource);
    ui_family = register_font(ui_font_resource);
    app.setFont(pixel_font(ui_family, ui_pixel_size));
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    qmlRegisterType<BrowserEditor>("BrowserEditor", 1, 0, "SourceEditor");
    qmlRegisterType<ScintillaQuick_source_preview>("BrowserEditor", 1, 0, "SourcePreview");
    QQuickView window;
    window.setResizeMode(QQuickView::SizeRootObjectToView);
    window.setTitle(QStringLiteral("ScintillaQuick Browser Editor"));
    window.resize(1100, 720);
    window.setColor(QColor("#1f1f1f"));
    window.setSource(QUrl(QStringLiteral("qrc:/editor/EditorView.qml")));
    if (!window.rootObject()) return 1;
    editor = window.rootObject()->findChild<BrowserEditor*>("document");
    overview = window.rootObject()->findChild<ScintillaQuick_source_preview*>("overview");
    if (!editor || !overview) qFatal("Editor view is incomplete");
    window.rootObject()->setProperty("fontFamilies", editor_fonts());
    overview->set_occurrence_source(&editor->occurrences);
    QObject::connect(editor, &ScintillaQuick_item::doubleClick, editor, [] {
        editor->occurrences.highlight_selected_word(editor);
    });
    QObject::connect(&editor->occurrences, &ScintillaQuick_occurrences::occurrence_rows_changed,
                     overview, [] { overview->set_occurrence_rows(editor->occurrences.occurrence_rows()); });
#ifdef Q_OS_WASM
    const auto refresh = [] {
        EM_ASM({ if (window.editorDemo) window.editorDemo.scheduleRefresh(); });
    };
    QObject::connect(editor, &ScintillaQuick_item::textChanged, editor, refresh);
    QObject::connect(editor, &ScintillaQuick_item::savePointChanged, editor, refresh);
#endif
    QObject::connect(overview, &ScintillaQuick_source_preview::line_requested, editor, [](int line) {
        // The preview reports one-based document lines. Scintilla scrolls in
        // display rows, which differ when text wraps or a block is folded.
        if (line < 1 || line > editor->send(SCI_GETLINECOUNT)) return;
        const auto row = editor->send(SCI_VISIBLEFROMDOCLINE, line - 1);
        const auto page = std::max<sptr_t>(1, editor->send(SCI_LINESONSCREEN));
        editor->scrollVertical(static_cast<int>(std::clamp<sptr_t>(
            row - page / 2, 0, editor->vertical_scroll_max())));
        editor->forceActiveFocus();
    });
    auto& item = *editor;
    item.setProperty("font", pixel_font(mono_family, editor_pixel_size, true));
    item.set_auto_line_number_margin(0);
    item.send(SCI_SETCODEPAGE, SC_CP_UTF8);
    item.send(SCI_SETTABINDENTS, 1);
    item.send(SCI_SETINDENTATIONGUIDES, SC_IV_LOOKBOTH);
    item.send(SCI_SETTABWIDTH, 4);
    item.send(SCI_SETINDENT, 4);
    item.send(SCI_SETUSETABS, 0);
    item.send(SCI_SETWRAPMODE, SC_WRAP_NONE);
    command(R"({"action":"sample","index":0})");
    window.show();
    item.forceActiveFocus();
    return app.exec();
}

#include "main.moc"
