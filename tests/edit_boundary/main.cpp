// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.

#include <scintillaquick/scintillaquick_item.h>

#include "scintillaquick_test_macros.h"

#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QDropEvent>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QEventLoop>
#include <QImage>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QList>
#include <QMimeData>
#include <QMouseEvent>
#include <QObject>
#include <QQuickWindow>

#include "Scintilla.h"

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace
{

int g_failures = 0;

class Event_editor final : public ScintillaQuick_item
{
public:
    void capture() { updatePolish(); }
    void deliver_drop(QDropEvent* event) { dropEvent(event); }
    void deliver_input_method(QInputMethodEvent* event) { inputMethodEvent(event); }
    using ScintillaQuick_item::cancel_input_method_composition;
    using ScintillaQuick_item::cross_platform_line_copy_enabled;
    using ScintillaQuick_item::mousePressEvent;
    using ScintillaQuick_item::set_cross_platform_line_copy_enabled;
    QVariant query_input_method(Qt::InputMethodQuery query) const { return inputMethodQuery(query); }
    QVariant query_input_method(Qt::InputMethodQuery query, QVariant argument) const
    {
        return inputMethodQuery(query, argument);
    }
};

class Colourise_counting_editor final : public ScintillaQuick_item
{
public:
    sptr_t send(unsigned int message, uptr_t w_param = 0, sptr_t l_param = 0) const override
    {
        if (message == SCI_COLOURISE && w_param == 0 && l_param == -1) {
            ++m_full_colourise_requests;
        }
        return ScintillaQuick_item::send(message, w_param, l_param);
    }

    int full_colourise_requests() const { return m_full_colourise_requests; }
    void reset_colourise_requests() { m_full_colourise_requests = 0; }

private:
    mutable int m_full_colourise_requests = 0;
};

QString text_of(ScintillaQuick_item& editor)
{
    return editor.property("text").toString();
}

ScintillaQuick_edit_result apply_exactly(const ScintillaQuick_edit_transaction& transaction)
{
    const std::vector<ScintillaQuick_edit_replacement> replacements(
        transaction.replacements.begin(),
        transaction.replacements.end());
    return {
        ScintillaQuick_edit_disposition::HANDLED,
        [replacements](ScintillaQuick_item& editor) {
            editor.send(SCI_BEGINUNDOACTION);
            for (const ScintillaQuick_edit_replacement& replacement : replacements) {
                editor.send(
                    SCI_SETTARGETRANGE,
                    static_cast<Scintilla::uptr_t>(replacement.position),
                    replacement.position + replacement.deleted_length);
                editor.send(
                    SCI_REPLACETARGET,
                    static_cast<Scintilla::uptr_t>(replacement.inserted_text.size()),
                    reinterpret_cast<Scintilla::sptr_t>(replacement.inserted_text.constData()));
            }
            editor.send(SCI_ENDUNDOACTION);
            const ScintillaQuick_edit_replacement& replacement = replacements.back();
            // Deletions retain the selection translated by Scintilla. An
            // insertion places the model-owned caret after the inserted text.
            if (replacement.inserted_text.isEmpty()) {
                return;
            }
            const Scintilla::Position caret = replacement.position + replacement.inserted_text.size();
            editor.send(SCI_SETSEL, caret, caret);
        },
    };
}

void test_handler_absent_preserves_direct_edit()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("ac"));
    editor.sends(SCI_INSERTTEXT, 1, "b");
    SQ_EXPECT(text_of(editor) == QStringLiteral("abc"));
}

void test_cursor_tracks_hover_without_clicks()
{
    class Host_editor final : public ScintillaQuick_item
    {
        void hoverMoveEvent(QHoverEvent* event) override
        {
            if (event->position().x() < 5)
                update_margin_text_cursor(event->position(), true);
            ScintillaQuick_item::hoverMoveEvent(event);
        }
    } editor;
    editor.setSize(QSizeF(640, 480));
    editor.setProperty("text", QStringLiteral("example"));
    editor.send(SCI_SETSEL, 1, 4);
    editor.send(SCI_SETMARGINWIDTHN, 0, 32);
    editor.send(SCI_SETMARGINWIDTHN, 1, 16);
    editor.send(SCI_SETMARGINCURSORN, 1, SC_CURSORWAIT);
    // Resolve the style and margin layout before the first pointer event.
    SQ_EXPECT(editor.send(SCI_POINTXFROMPOSITION, 0, 0) >= 48);
    SQ_EXPECT(editor.acceptHoverEvents());
    const auto hover = [&](QEvent::Type type, int x, Qt::CursorShape shape) {
        const QPointF point(x, 10);
        QHoverEvent event(type, point, point, QPointF());
        QCoreApplication::sendEvent(&editor, &event);
        SQ_EXPECT(editor.cursor().shape() == shape);
    };
    hover(QEvent::HoverEnter, 75, Qt::IBeamCursor);
    hover(QEvent::HoverMove, 20, Qt::ArrowCursor);
    hover(QEvent::HoverMove, 40, Qt::WaitCursor);
    hover(QEvent::HoverMove, 2, Qt::PointingHandCursor);
    hover(QEvent::HoverMove, 75, Qt::IBeamCursor);
    SQ_EXPECT(editor.send(SCI_GETANCHOR) == 1);
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 4);
    SQ_EXPECT(!editor.hasActiveFocus());
}

void test_find_panel_returns_keyboard_focus_to_document()
{
    QQuickWindow window;
    window.resize(640, 480);
    ScintillaQuick_item editor(window.contentItem());
    editor.setSize(QSizeF(640, 480));
    window.show();
    window.requestActivate();
    QCoreApplication::processEvents();

    for (const QString& field_name : {QStringLiteral("scintillaquickFindField"),
             QStringLiteral("scintillaquickReplaceField")}) {
        editor.setProperty("text", QStringLiteral("source"));
        editor.setFindText(QStringLiteral("needle"));
        editor.setReplacementText(QStringLiteral("swap"));
        editor.send(SCI_SETSEL, 0, 0);
        editor.showFindReplace();
        auto* field = editor.findChild<QQuickItem*>(field_name);
        SQ_EXPECT(field != nullptr);
        if (!field) {
            continue;
        }
        field->forceActiveFocus();
        SQ_EXPECT(window.activeFocusItem() == field);
        editor.setFindText(QStringLiteral("visible needle"));
        editor.setReplacementText(QStringLiteral("visible swap"));
        SQ_EXPECT(window.activeFocusItem() == field);

        // Clicking back into the source should leave the panel visible, but
        // route the next typed character to the document at the clicked caret.
        // Space the two clicks apart so Scintilla treats both as single clicks.
        const int offset = field_name == QStringLiteral("scintillaquickFindField") ? 2 : 5;
        const QPointF point(editor.send(SCI_POINTXFROMPOSITION, 0, offset) + 1,
            editor.send(SCI_TEXTHEIGHT, 0) / 2);
        QMouseEvent press(QEvent::MouseButtonPress, point, point, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, point, point, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&editor, &press);
        QCoreApplication::sendEvent(&editor, &release);
        SQ_EXPECT(editor.findPanelVisible());
        SQ_EXPECT(window.activeFocusItem() == &editor);
        QKeyEvent insert(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
        QCoreApplication::sendEvent(&window, &insert);
        SQ_EXPECT(text_of(editor) == QStringLiteral("source").insert(offset, QLatin1Char('x')));
        SQ_EXPECT(editor.findText() == QStringLiteral("visible needle"));
        SQ_EXPECT(editor.replacementText() == QStringLiteral("visible swap"));
        editor.send(SCI_UNDO);
        editor.send(SCI_SETSEL, 0, 0);
        field->forceActiveFocus();

        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(&window, &escape);
        SQ_EXPECT(!editor.findPanelVisible());
        SQ_EXPECT(window.activeFocusItem() == &editor);
        // Updating hidden search fields (for example through an embedding
        // application's Replace All action) must not reclaim document focus.
        editor.setFindText(QStringLiteral("updated needle"));
        editor.setReplacementText(QStringLiteral("updated swap"));
        SQ_EXPECT(window.activeFocusItem() == &editor);
        QKeyEvent typing(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
        QCoreApplication::sendEvent(&window, &typing);
        SQ_EXPECT(text_of(editor) == QStringLiteral("xsource"));
        SQ_EXPECT(editor.findText() == QStringLiteral("updated needle"));
        SQ_EXPECT(editor.replacementText() == QStringLiteral("updated swap"));
        editor.send(SCI_UNDO);
        SQ_EXPECT(text_of(editor) == QStringLiteral("source"));
    }
}

void test_context_menu_focus_handoff()
{
    QQuickItem scope;
    QQuickItem previous(&scope);
    QQuickItem menu(&scope);
    Event_editor editor;
    editor.setParentItem(&scope);
    previous.forceActiveFocus();
    SQ_EXPECT(previous.hasFocus());

    bool requested = false;
    QObject::connect(&editor, &ScintillaQuick_item::showContextMenu, &menu, [&] {
        requested = true;
        SQ_EXPECT(editor.hasFocus());
        menu.forceActiveFocus();
    });

    const QPointF position(100, 10);
    QMouseEvent press(QEvent::MouseButtonPress, position, position,
        Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    editor.mousePressEvent(&press);
    SQ_EXPECT(requested);
    SQ_EXPECT(menu.hasFocus());
}

void test_context_menu_finds_selected_word()
{
    Event_editor editor;
    editor.setWidth(640);
    editor.setHeight(240);
    editor.setProperty("text", QStringLiteral("search this needle here"));
    editor.send(SCI_SETSEL, 12, 18);
    editor.setFindText(QStringLiteral("previous"));

    std::optional<int> find_command;
    QObject::connect(&editor, &ScintillaQuick_item::addToContextMenu, &editor,
        [&](int id, const QString& label, bool enabled) {
            if (label == QStringLiteral("Find") && enabled) {
                find_command = id;
            }
        });
    const QPointF point(
        editor.send(SCI_POINTXFROMPOSITION, 0, 14),
        editor.send(SCI_POINTYFROMPOSITION, 0, 14) + 1);
    QMouseEvent press(QEvent::MouseButtonPress, point, point,
        Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    editor.mousePressEvent(&press);
    SQ_EXPECT(find_command.has_value());
    if (find_command) {
        editor.cmdContextMenu(*find_command);
        SQ_EXPECT(editor.findPanelVisible());
        SQ_EXPECT(editor.findText() == QStringLiteral("needle"));
    }
}

void test_handler_dispositions_and_reentrant_apply()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("ac"));

    int calls = 0;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            ++calls;
            SQ_EXPECT(transaction.transaction_id != 0);
            SQ_EXPECT(transaction.replacements.size() == 1);
            SQ_EXPECT(transaction.replacements.front().position == 1);
            SQ_EXPECT(transaction.replacements.front().inserted_text == QByteArray("b"));
            return apply_exactly(transaction);
        });
    editor.sends(SCI_INSERTTEXT, 1, "b");
    SQ_EXPECT(calls == 1);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abc"));

    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::REJECTED, {}};
        });
    SQ_EXPECT(editor.sends(SCI_INSERTTEXT, 0, "x") == 0);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abc"));
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
    editor.send(SCI_SETSTATUS, SC_STATUS_OK);

    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction&) {
            editor.sends(SCI_INSERTTEXT, 0, "forbidden");
            return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::DECLINED, {}};
        });
    editor.sends(SCI_INSERTTEXT, 0, "z");
    SQ_EXPECT(text_of(editor) == QStringLiteral("zabc"));
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
}

void test_handler_snapshot_and_transaction_cleanup()
{
    ScintillaQuick_item self_clearing_editor;
    self_clearing_editor.setProperty("text", QStringLiteral("a"));
    auto state = std::make_shared<int>(1001);
    self_clearing_editor.set_edit_handler(
        [&self_clearing_editor, state](const ScintillaQuick_edit_transaction&) {
            self_clearing_editor.set_edit_handler({});
            SQ_EXPECT(*state == 1001);
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::DECLINED,
                {}};
        });
    state.reset();
    self_clearing_editor.sends(SCI_INSERTTEXT, 1, "b");
    SQ_EXPECT(text_of(self_clearing_editor) == QStringLiteral("ab"));

    ScintillaQuick_item transaction_editor;
    transaction_editor.setProperty("text", QStringLiteral("a"));
    transaction_editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::DECLINED,
                {}};
        });
    transaction_editor.send(SCI_BEGINUNDOACTION);
    transaction_editor.set_edit_handler({});
    transaction_editor.send(SCI_ENDUNDOACTION);

    std::vector<std::uint64_t> transaction_ids;
    transaction_editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            transaction_ids.push_back(transaction.transaction_id);
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::DECLINED,
                {}};
        });
    transaction_editor.sends(SCI_INSERTTEXT, 1, "b");
    transaction_editor.sends(SCI_INSERTTEXT, 2, "c");
    SQ_EXPECT(transaction_ids.size() == 2);
    if (transaction_ids.size() == 2) {
        SQ_EXPECT(transaction_ids[0] != transaction_ids[1]);
    }
}

void test_direct_message_result_conventions()
{
    ScintillaQuick_item rejected_editor;
    rejected_editor.setProperty("text", QStringLiteral("abcd"));
    rejected_editor.send(SCI_SETTARGETRANGE, 1, 3);
    rejected_editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::REJECTED, {}};
        });
    const Scintilla::sptr_t rejected = rejected_editor.send(
        SCI_REPLACETARGET,
        1,
        reinterpret_cast<Scintilla::sptr_t>("X"));
    SQ_EXPECT(rejected == 0);
    SQ_EXPECT(text_of(rejected_editor) == QStringLiteral("abcd"));
    SQ_EXPECT(rejected_editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);

    ScintillaQuick_item declined_editor;
    declined_editor.setProperty("text", QStringLiteral("abcd"));
    declined_editor.send(SCI_SETTARGETRANGE, 1, 3);
    declined_editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::DECLINED, {}};
        });
    const Scintilla::sptr_t declined = declined_editor.send(
        SCI_REPLACETARGET,
        1,
        reinterpret_cast<Scintilla::sptr_t>("X"));
    SQ_EXPECT(declined == 1);
    SQ_EXPECT(text_of(declined_editor) == QStringLiteral("aXd"));

    ScintillaQuick_item handled_editor;
    handled_editor.setProperty("text", QStringLiteral("abcd"));
    handled_editor.send(SCI_SETTARGETRANGE, 1, 3);
    handled_editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction& transaction) {
            return apply_exactly(transaction);
        });
    const Scintilla::sptr_t handled = handled_editor.send(
        SCI_REPLACETARGET,
        1,
        reinterpret_cast<Scintilla::sptr_t>("X"));
    SQ_EXPECT(handled == 1);
    SQ_EXPECT(text_of(handled_editor) == QStringLiteral("aXd"));

    handled_editor.send(
        SCI_SETTEXT,
        0,
        reinterpret_cast<Scintilla::sptr_t>("new"));
    SQ_EXPECT(text_of(handled_editor) == QStringLiteral("new"));
}

void test_handler_evaluation_isolation()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abcd"));
    editor.send(SCI_SETSEL, 1, 3);
    editor.send(SCI_SETTARGETRANGE, 1, 2);

    int calls = 0;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction&) {
            ++calls;
            editor.send(SCI_SETTARGETRANGE, 0, 4);
            editor.send(SCI_BEGINUNDOACTION);
            SQ_EXPECT(editor.send(SCI_GETDIRECTPOINTER) == 0);

            QKeyEvent nested_key(
                QEvent::KeyPress,
                Qt::Key_X,
                Qt::NoModifier,
                QStringLiteral("X"));
            QGuiApplication::sendEvent(&editor, &nested_key);
            SQ_EXPECT(nested_key.isAccepted());

            QMouseEvent nested_mouse(
                QEvent::MouseButtonPress,
                QPointF(0.0, 0.0),
                QPointF(0.0, 0.0),
                Qt::LeftButton,
                Qt::LeftButton,
                Qt::NoModifier);
            QGuiApplication::sendEvent(&editor, &nested_mouse);
            SQ_EXPECT(nested_mouse.isAccepted());

            QInputMethodEvent nested_preedit(QStringLiteral("q"), {});
            QGuiApplication::sendEvent(&editor, &nested_preedit);
            SQ_EXPECT(nested_preedit.isAccepted());
            SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 1);
            SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 3);
            SQ_EXPECT(editor.send(SCI_GETTARGETSTART) == 1);
            SQ_EXPECT(editor.send(SCI_GETTARGETEND) == 2);
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::DECLINED,
                {}};
        });

    const Scintilla::sptr_t replaced = editor.send(
        SCI_REPLACETARGET,
        1,
        reinterpret_cast<Scintilla::sptr_t>("Z"));
    SQ_EXPECT(replaced == 1);
    SQ_EXPECT(calls == 1);
    SQ_EXPECT(text_of(editor) == QStringLiteral("aZcd"));
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
}

void test_direct_status_reports_handler_rejection()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abcd"));
    editor.send(SCI_SETTARGETRANGE, 1, 3);

    auto direct_status = reinterpret_cast<SciFnDirectStatus>(
        editor.send(SCI_GETDIRECTSTATUSFUNCTION));
    const Scintilla::sptr_t direct_pointer = editor.send(SCI_GETDIRECTPOINTER);
    SQ_EXPECT(direct_status != nullptr);
    SQ_EXPECT(direct_pointer != 0);

    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction&) {
            SQ_EXPECT(editor.send(SCI_GETLENGTH) == 4);
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::REJECTED,
                {}};
        });

    editor.send(SCI_SETSTATUS, SC_STATUS_WARN_REGEX);
    int status = SC_STATUS_OK;
    const Scintilla::sptr_t replaced = direct_status(
        direct_pointer,
        SCI_REPLACETARGET,
        1,
        reinterpret_cast<Scintilla::sptr_t>("X"),
        &status);
    SQ_EXPECT(replaced == 0);
    SQ_EXPECT(status == SC_STATUS_FAILURE);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
}

void test_selection_replacement_and_target_return()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abcd"));
    editor.send(SCI_SETSEL, 1, 3);

    ScintillaQuick_edit_replacement observed;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            observed = transaction.replacements.front();
            return apply_exactly(transaction);
        });
    SQ_EXPECT(editor.send(SCI_REPLACESEL, 0, reinterpret_cast<Scintilla::sptr_t>("XY")) == 0);
    SQ_EXPECT(observed.position == 1);
    SQ_EXPECT(observed.deleted_length == 2);
    SQ_EXPECT(observed.inserted_text == QByteArray("XY"));
    SQ_EXPECT(text_of(editor) == QStringLiteral("aXYd"));
    SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 3);
    SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 3);

    editor.send(SCI_SETTARGETRANGE, 1, 3);
    const Scintilla::sptr_t replaced = editor.send(
        SCI_REPLACETARGET,
        3,
        reinterpret_cast<Scintilla::sptr_t>("uvw"));
    SQ_EXPECT(replaced == 3);
    SQ_EXPECT(text_of(editor) == QStringLiteral("auvwd"));
    SQ_EXPECT(editor.send(SCI_GETTARGETSTART) == 1);
    SQ_EXPECT(editor.send(SCI_GETTARGETEND) == 4);
}

void test_replace_all_transaction_grouping()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("one one one"));
    editor.setFindText(QStringLiteral("one"));
    editor.setReplacementText(QStringLiteral("two"));

    std::vector<std::uint64_t> ids;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            ids.push_back(transaction.transaction_id);
            return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::DECLINED, {}};
        });
    SQ_EXPECT(editor.replaceAll() == 3);
    SQ_EXPECT(text_of(editor) == QStringLiteral("two two two"));
    SQ_EXPECT(ids.size() == 3);
    SQ_EXPECT(ids[0] != 0 && ids[0] == ids[1] && ids[1] == ids[2]);
}

void test_keyboard_overtype_normalization()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abcd"));
    editor.send(SCI_SETSEL, 1, 1);
    editor.send(SCI_SETOVERTYPE, 1);

    ScintillaQuick_edit_replacement observed;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            observed = transaction.replacements.front();
            return apply_exactly(transaction);
        });
    QKeyEvent event(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("X"));
    QGuiApplication::sendEvent(&editor, &event);
    SQ_EXPECT(event.isAccepted());
    SQ_EXPECT(observed.position == 1);
    SQ_EXPECT(observed.deleted_length == 1);
    SQ_EXPECT(observed.inserted_text == QByteArray("X"));
    SQ_EXPECT(text_of(editor) == QStringLiteral("aXcd"));
}

void test_keyboard_delete_back_not_line_preserves_line_start()
{
    constexpr Scintilla::Position k_line_start = 5;

    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("left\nright"));
    editor.send(SCI_SETSEL, k_line_start, k_line_start);
    editor.send(SCI_ASSIGNCMDKEY, SCK_BACK, SCI_DELETEBACKNOTLINE);

    int handler_calls = 0;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            ++handler_calls;
            return apply_exactly(transaction);
        });

    int key_pressed_count = 0;
    QObject::connect(
        &editor,
        &ScintillaQuick_item::keyPressed,
        [&](QKeyEvent*) { ++key_pressed_count; });

    QKeyEvent event(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    QGuiApplication::sendEvent(&editor, &event);

    SQ_EXPECT(event.isAccepted());
    SQ_EXPECT(key_pressed_count == 1);
    SQ_EXPECT(handler_calls == 0);
    SQ_EXPECT(text_of(editor) == QStringLiteral("left\nright"));
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == k_line_start);
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_OK);
}

void test_keyboard_delete_boundaries_are_no_ops()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abcd"));

    int handler_calls = 0;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction&) {
            ++handler_calls;
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::DECLINED,
                {}};
        });

    int key_pressed_count = 0;
    QObject::connect(
        &editor,
        &ScintillaQuick_item::keyPressed,
        [&](QKeyEvent*) { ++key_pressed_count; });

    editor.send(SCI_SETSEL, 0, 0);
    QKeyEvent backspace_event(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    QGuiApplication::sendEvent(&editor, &backspace_event);
    SQ_EXPECT(backspace_event.isAccepted());
    SQ_EXPECT(key_pressed_count == 1);
    SQ_EXPECT(handler_calls == 0);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 0);
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_OK);

    editor.send(SCI_SETSEL, 4, 4);
    editor.send(SCI_SETSTATUS, SC_STATUS_OK);
    QKeyEvent delete_event(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    QGuiApplication::sendEvent(&editor, &delete_event);
    SQ_EXPECT(delete_event.isAccepted());
    SQ_EXPECT(key_pressed_count == 2);
    SQ_EXPECT(handler_calls == 0);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 4);
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_OK);
}

void test_keyboard_backspace_unindents_only_blocks_unindent()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("    value"));
    editor.send(SCI_SETSEL, 7, 7);
    editor.send(SCI_SETBACKSPACEUNINDENTS, 1);

    int handler_calls = 0;
    ScintillaQuick_edit_replacement observed;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            ++handler_calls;
            observed = transaction.replacements.front();
            return apply_exactly(transaction);
        });

    int key_pressed_count = 0;
    QObject::connect(
        &editor,
        &ScintillaQuick_item::keyPressed,
        [&](QKeyEvent*) { ++key_pressed_count; });

    QKeyEvent event(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    QGuiApplication::sendEvent(&editor, &event);

    SQ_EXPECT(event.isAccepted());
    SQ_EXPECT(key_pressed_count == 1);
    SQ_EXPECT(handler_calls == 1);
    SQ_EXPECT(observed.position == 6);
    SQ_EXPECT(observed.deleted_length == 1);
    SQ_EXPECT(observed.inserted_text.isEmpty());
    SQ_EXPECT(text_of(editor) == QStringLiteral("    vaue"));
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_OK);
}

void test_direct_delete_back_normalization()
{
    constexpr Scintilla::Position k_line_start = 6;

    ScintillaQuick_item handled_editor;
    handled_editor.setProperty("text", QStringLiteral("left\r\nright"));
    handled_editor.send(SCI_SETSEL, k_line_start, k_line_start);

    ScintillaQuick_edit_replacement handled_replacement;
    handled_editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            handled_replacement = transaction.replacements.front();
            return apply_exactly(transaction);
        });
    SQ_EXPECT(handled_editor.send(SCI_DELETEBACK) == 0);
    SQ_EXPECT(handled_replacement.position == 4);
    SQ_EXPECT(handled_replacement.deleted_length == 2);
    SQ_EXPECT(handled_replacement.inserted_text.isEmpty());
    SQ_EXPECT(text_of(handled_editor) == QStringLiteral("leftright"));

    ScintillaQuick_item declined_editor;
    declined_editor.setProperty("text", QStringLiteral("left\r\nright"));
    declined_editor.send(SCI_SETSEL, k_line_start, k_line_start);

    ScintillaQuick_edit_replacement declined_replacement;
    declined_editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            declined_replacement = transaction.replacements.front();
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::DECLINED,
                {}};
        });
    SQ_EXPECT(declined_editor.send(SCI_DELETEBACK) == 0);
    SQ_EXPECT(declined_replacement.position == 4);
    SQ_EXPECT(declined_replacement.deleted_length == 2);
    SQ_EXPECT(declined_replacement.inserted_text.isEmpty());
    SQ_EXPECT(text_of(declined_editor) == QStringLiteral("leftright"));

    ScintillaQuick_item rejected_editor;
    rejected_editor.setProperty("text", QStringLiteral("left\r\nright"));
    rejected_editor.send(SCI_SETSEL, k_line_start, k_line_start);

    ScintillaQuick_edit_replacement rejected_replacement;
    rejected_editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            rejected_replacement = transaction.replacements.front();
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::REJECTED,
                {}};
        });
    SQ_EXPECT(rejected_editor.send(SCI_DELETEBACK) == 0);
    SQ_EXPECT(rejected_replacement.position == 4);
    SQ_EXPECT(rejected_replacement.deleted_length == 2);
    SQ_EXPECT(rejected_replacement.inserted_text.isEmpty());
    SQ_EXPECT(text_of(rejected_editor) == QStringLiteral("left\r\nright"));
    SQ_EXPECT(rejected_editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);

    ScintillaQuick_item native_editor;
    native_editor.setProperty("text", QStringLiteral("left\r\nright"));
    native_editor.send(SCI_SETSEL, k_line_start, k_line_start);
    SQ_EXPECT(native_editor.send(SCI_DELETEBACK) == 0);
    SQ_EXPECT(text_of(native_editor) == QStringLiteral("leftright"));

    ScintillaQuick_item unindent_editor;
    unindent_editor.setProperty("text", QStringLiteral("    value"));
    unindent_editor.send(SCI_SETSEL, 4, 4);
    unindent_editor.send(SCI_SETBACKSPACEUNINDENTS, 1);

    int unindent_handler_calls = 0;
    unindent_editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction&) {
            ++unindent_handler_calls;
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::DECLINED,
                {}};
        });
    SQ_EXPECT(unindent_editor.send(SCI_DELETEBACK) == 0);
    SQ_EXPECT(unindent_handler_calls == 0);
    SQ_EXPECT(text_of(unindent_editor) == QStringLiteral("    value"));
    SQ_EXPECT(unindent_editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
}

void test_committed_ime_restores_preedit_selection()
{
    Event_editor editor;
    editor.setProperty("text", QStringLiteral("abcd"));
    editor.send(SCI_SETSEL, 1, 3);

    ScintillaQuick_edit_replacement observed;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            observed = transaction.replacements.front();
            return apply_exactly(transaction);
        });

    QInputMethodEvent preedit(QStringLiteral("x"), {});
    editor.deliver_input_method(&preedit);
    SQ_EXPECT(preedit.isAccepted());

    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("Y"));
    editor.deliver_input_method(&commit);
    SQ_EXPECT(commit.isAccepted());
    SQ_EXPECT(observed.position == 1);
    SQ_EXPECT(observed.deleted_length == 2);
    SQ_EXPECT(observed.inserted_text == QByteArray("Y"));
    SQ_EXPECT(text_of(editor) == QStringLiteral("aYd"));

    editor.setProperty("text", QStringLiteral("abcd"));
    editor.send(SCI_SETSEL, 1, 3);
    QInputMethodEvent cancelled_preedit(QStringLiteral("q"), {});
    editor.deliver_input_method(&cancelled_preedit);
    QInputMethodEvent cancel;
    editor.deliver_input_method(&cancel);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
    SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 1);
    SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 3);
}

struct Ime_edits
{
    int calls = 0;
    std::vector<ScintillaQuick_edit_replacement> replacements;
};

void observe_ime_edits(Event_editor& editor, Ime_edits& observed)
{
    editor.set_edit_handler(
        [&observed](const ScintillaQuick_edit_transaction& transaction) {
            ++observed.calls;
            observed.replacements.assign(transaction.replacements.begin(), transaction.replacements.end());
            return apply_exactly(transaction);
        });
}

void expect_ime_context(
    const Event_editor& editor,
    const QString& surrounding,
    int cursor,
    int anchor,
    int absolute,
    const QString& selection = {})
{
    SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition).toInt() == cursor);
    SQ_EXPECT(editor.query_input_method(Qt::ImAnchorPosition).toInt() == anchor);
    SQ_EXPECT(editor.query_input_method(Qt::ImAbsolutePosition).toInt() == absolute);
    SQ_EXPECT(editor.query_input_method(Qt::ImSurroundingText).toString() == surrounding);
    SQ_EXPECT(editor.query_input_method(Qt::ImTextBeforeCursor).toString() == surrounding.left(cursor));
    SQ_EXPECT(editor.query_input_method(Qt::ImTextAfterCursor).toString() == surrounding.mid(cursor));
    SQ_EXPECT(editor.query_input_method(Qt::ImCurrentSelection).toString() == selection);
}

void expect_ime_carets(const Event_editor& editor, std::initializer_list<int> carets, int main)
{
    SQ_EXPECT(editor.send(SCI_GETSELECTIONS) == (int)carets.size());
    SQ_EXPECT(editor.send(SCI_GETMAINSELECTION) == main);
    int range = 0;
    for (const int caret : carets) {
        const auto actual_caret  = editor.send(SCI_GETSELECTIONNCARET,  range);
        const auto actual_anchor = editor.send(SCI_GETSELECTIONNANCHOR, range);
        SQ_EXPECT(actual_caret == caret);
        SQ_EXPECT(actual_anchor == caret);
        SQ_EXPECT(editor.send(SCI_GETSELECTIONNCARETVIRTUALSPACE,  range) == 0);
        SQ_EXPECT(editor.send(SCI_GETSELECTIONNANCHORVIRTUALSPACE, range) == 0);
        if (actual_caret != caret || actual_anchor != caret) {
            std::fprintf(stderr, "IME range=%d expected caret/anchor=%d actual=%lld/%lld main=%d\n",
                range, caret, (long long)actual_caret, (long long)actual_anchor, main);
        }
        ++range;
    }
}

void test_frozen_preedit_cancellation_preserves_committed_document()
{
    for (const bool readonly : {false, true}) {
        for (const bool overtype : {false, true}) {
            for (const bool handled : {false, true}) {
                Event_editor editor;
                Event_editor shared_view;
                editor.setProperty("text", QStringLiteral("abcd"));
                editor.send(SCI_EMPTYUNDOBUFFER);
                editor.sends(SCI_INSERTTEXT, 4, "!");
                shared_view.send(SCI_SETDOCPOINTER, 0, editor.send(SCI_GETDOCPOINTER));
                editor.send(SCI_SETSEL, 1, 1);
                editor.send(SCI_SETOVERTYPE, overtype);
                Ime_edits observed;
                if (handled) {
                    observe_ime_edits(editor, observed);
                }

                QInputMethodEvent preedit(QStringLiteral("XY"), {});
                editor.deliver_input_method(&preedit);
                SQ_EXPECT(editor.input_method_composing());
                SQ_EXPECT(text_of(editor) != QStringLiteral("abcd!"));
                if (readonly) {
                    editor.send(SCI_SETREADONLY, 1);
                }
                else {
                    editor.send(SCI_STYLESETCHANGEABLE, 0, 0);
                }

                int rollback_notifications = 0;
                int modify_attempts = 0;
                const auto connection = QObject::connect(&editor, &ScintillaQuick_item::notificationReceived, &editor, [
                        &editor, &shared_view, &rollback_notifications, &modify_attempts, readonly
                    ](
                        const ScintillaQuick_notification& notification)
                    {
                        if (notification.code == Scintilla::Notification::ModifyAttemptRO) {
                            ++modify_attempts;
                        }
                        if (notification.code == Scintilla::Notification::Modified &&
                            ((int)notification.modificationType & SC_PERFORMED_UNDO) != 0)
                        {
                            ++rollback_notifications;
                            SQ_EXPECT(editor.send(SCI_GETREADONLY) == readonly);
                            SQ_EXPECT(shared_view.send(SCI_GETREADONLY) == readonly);
                        }
                    });

                editor.cancel_input_method_composition();
                SQ_EXPECT(!editor.input_method_composing());
                SQ_EXPECT(text_of(editor) == QStringLiteral("abcd!"));
                SQ_EXPECT(text_of(shared_view) == QStringLiteral("abcd!"));
                SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 1);
                SQ_EXPECT(editor.send(SCI_GETANCHOR) == 1);
                SQ_EXPECT(editor.send(SCI_GETOVERTYPE) == overtype);
                SQ_EXPECT(editor.send(SCI_GETREADONLY) == readonly);
                SQ_EXPECT(editor.send(SCI_STYLEGETCHANGEABLE, 0) == readonly);
                SQ_EXPECT(observed.calls == 0);
                SQ_EXPECT(rollback_notifications != 0);
                SQ_EXPECT(modify_attempts == 0);
                expect_ime_context(editor, QStringLiteral("abcd!"), 1, 1, 1);

                const auto revision = editor.native_content_revision();
                editor.cancel_input_method_composition();
                SQ_EXPECT(editor.native_content_revision() == revision);

                QObject::disconnect(connection);
                editor.set_edit_handler({});
                editor.send(SCI_SETREADONLY, 0);
                editor.send(SCI_STYLESETCHANGEABLE, 0, 1);
                editor.send(SCI_UNDO);
                SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
                SQ_EXPECT(text_of(shared_view) == QStringLiteral("abcd"));
                SQ_EXPECT(editor.send(SCI_CANUNDO) == 0);
                editor.send(SCI_REDO);
                SQ_EXPECT(text_of(editor) == QStringLiteral("abcd!"));
            }
        }
    }
}

void test_frozen_preedit_cancellation_restores_selection()
{
    for (const bool reverse : {false, true}) {
        Event_editor editor;
        editor.setProperty("text", QStringLiteral("abcdef"));
        const int anchor = reverse ? 4 : 1;
        const int caret  = reverse ? 1 : 4;
        editor.send(SCI_SETSEL, anchor, caret);
        Ime_edits observed;
        observe_ime_edits(editor, observed);

        QInputMethodEvent preedit(QStringLiteral("XY"), {});
        editor.deliver_input_method(&preedit);
        SQ_EXPECT(text_of(editor) == QStringLiteral("aXYef"));
        editor.send(SCI_SETREADONLY, 1);
        editor.cancel_input_method_composition();
        SQ_EXPECT(text_of(editor) == QStringLiteral("abcdef"));
        SQ_EXPECT(editor.send(SCI_GETANCHOR) == anchor);
        SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == caret);
        SQ_EXPECT(editor.send(SCI_GETREADONLY) == 1);
        SQ_EXPECT(observed.calls == 0);
        SQ_EXPECT(!editor.input_method_composing());
    }
}

void test_frozen_preedit_cancellation_restores_multiple_carets()
{
    for (const bool overtype : {false, true}) {
        for (const int main : {0, 1}) {
            Event_editor editor;
            editor.setProperty("text", QStringLiteral("abcdef"));
            editor.send(SCI_SETMULTIPLESELECTION, 1);
            editor.send(SCI_SETADDITIONALSELECTIONTYPING, 1);
            editor.send(SCI_SETSEL, 1, 1);
            editor.send(SCI_ADDSELECTION, 2, 2);
            editor.send(SCI_SETMAINSELECTION, main);
            editor.send(SCI_SETOVERTYPE, overtype);
            QInputMethodEvent preedit(QStringLiteral("XY"), {});
            editor.deliver_input_method(&preedit);
            SQ_EXPECT(editor.input_method_composing());

            editor.send(SCI_SETREADONLY, 1);
            editor.cancel_input_method_composition();
            SQ_EXPECT(text_of(editor) == QStringLiteral("abcdef"));
            SQ_EXPECT(!editor.input_method_composing());
            SQ_EXPECT(editor.send(SCI_GETREADONLY) == 1);
            SQ_EXPECT(editor.send(SCI_GETOVERTYPE) == overtype);
            expect_ime_carets(editor, {1, 2}, main);
        }
    }
}

void test_preedit_cancellation_survives_document_rebinding()
{
    for (const bool shared : {false, true}) {
        Event_editor editor;
        Event_editor retained_view;
        Event_editor destination;
        editor.setProperty("text", QStringLiteral("original"));
        destination.setProperty("text", QStringLiteral("destination"));
        destination.send(SCI_SETSEL, 3, 7);
        if (shared) {
            retained_view.send(SCI_SETDOCPOINTER, 0, editor.send(SCI_GETDOCPOINTER));
        }
        editor.send(SCI_SETSEL, 1, 1);
        QInputMethodEvent preedit(QStringLiteral("XY"), {});
        editor.deliver_input_method(&preedit);
        editor.send(SCI_SETREADONLY, 1);

        bool rebound = false;
        QObject::connect(&editor, &ScintillaQuick_item::notificationReceived, &editor, [
                &editor, &destination, &rebound
            ](
                const ScintillaQuick_notification& notification)
            {
                if (rebound || notification.code != Scintilla::Notification::Modified ||
                    ((int)notification.modificationType & SC_MOD_DELETETEXT) == 0)
                {
                    return;
                }
                rebound = true;
                editor.send(SCI_SETDOCPOINTER, 0, destination.send(SCI_GETDOCPOINTER));
                editor.send(SCI_SETSEL, 3, 7);
            });

        editor.cancel_input_method_composition();
        SQ_EXPECT(rebound);
        SQ_EXPECT(!editor.input_method_composing());
        SQ_EXPECT(text_of(editor) == QStringLiteral("destination"));
        SQ_EXPECT(text_of(destination) == QStringLiteral("destination"));
        SQ_EXPECT(editor.send(SCI_GETDOCPOINTER) == destination.send(SCI_GETDOCPOINTER));
        SQ_EXPECT(editor.send(SCI_GETREADONLY) == 0);
        SQ_EXPECT(editor.send(SCI_GETANCHOR) == 3);
        SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 7);
        if (shared) {
            SQ_EXPECT(text_of(retained_view) == QStringLiteral("original"));
            SQ_EXPECT(retained_view.send(SCI_GETREADONLY) == 1);
        }
        editor.cancel_input_method_composition();
        SQ_EXPECT(text_of(editor) == QStringLiteral("destination"));
    }
}

void test_ime_queries_exclude_preedit()
{
    // Qt's logical queries exclude preedit, including its Cursor offset.
    // Newlines and overtype must not change the committed paragraph either.
    const QString surrounding = QString::fromUcs4(U"\u00E9\U0001F600xyz");
    const QString committed   = QStringLiteral("prefix\n\n") + surrounding;
    const QString preedits[] = {
        QString::fromUcs4(U"\U0001F600Y"),
        QStringLiteral("x\n\nY"),
        QString::fromUcs4(U"\uAC00Y"),
    };
    for (const bool handled : {false, true}) {
        for (const bool overtype : {false, true}) {
            for (const QString& preedit : preedits) {
                Event_editor editor;
                editor.setWidth(640);
                editor.setHeight(240);
                editor.setProperty("text", committed);
                editor.send(SCI_SETSEL,      14, 14);
                editor.send(SCI_SETOVERTYPE, overtype);
                if (handled) {
                    editor.set_edit_handler(apply_exactly);
                }
                for (const int cursor : {0, (int)preedit.size()}) {
                    QInputMethodEvent composing(preedit, {
                        {QInputMethodEvent::Cursor, cursor, 1, {}},
                    });
                    editor.deliver_input_method(&composing);
                    expect_ime_context(editor, surrounding, 3, 3, 11);

                    const auto visual_caret = editor.send(SCI_GETCURRENTPOS);
                    const QRectF rectangle  = editor.query_input_method(Qt::ImCursorRectangle).toRectF();
                    SQ_EXPECT(qAbs(rectangle.x() - editor.send(SCI_POINTXFROMPOSITION, 0, visual_caret)) <= 1);
                    SQ_EXPECT(rectangle.y() == editor.send(SCI_POINTYFROMPOSITION, 0, visual_caret));
                    SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition, rectangle.center()).toInt() == 3);
                }
                QInputMethodEvent cancel;
                editor.deliver_input_method(&cancel);
                SQ_EXPECT(text_of(editor) == committed);
                expect_ime_context(editor, surrounding, 3, 3, 11);
            }
        }
    }
}

void test_ime_point_queries_exclude_preedit()
{
    Event_editor editor;
    editor.setWidth(640);
    editor.setHeight(240);
    editor.setProperty("text", QString::fromUcs4(U"\u00E9\U0001F600xy"));
    editor.send(SCI_SETSEL, 6, 6);
    QInputMethodEvent composing(QString::fromUcs4(U"\U0001F600Y"), {
        {QInputMethodEvent::Cursor, 2, 1, {}},
    });
    editor.deliver_input_method(&composing);

    const std::pair<Scintilla::Position, int> positions[] = {
        {2, 1}, {6, 3}, {10, 3}, {11, 3}, {12, 4}, {13, 5},
    };
    for (const auto& [byte_position, logical_position] : positions) {
        const QPointF point(
            editor.send(SCI_POINTXFROMPOSITION, 0, byte_position),
            editor.send(SCI_POINTYFROMPOSITION, 0, byte_position) + 1);
        SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition, point).toInt() == logical_position);
    }
}

void test_ime_queries_with_multiple_carets()
{
    Event_editor editor;
    editor.setProperty("text", QStringLiteral("ab cd"));
    editor.send(SCI_SETMULTIPLESELECTION,         1);
    editor.send(SCI_SETADDITIONALSELECTIONTYPING, 1);
    editor.send(SCI_SETSEL,                      1, 1);
    editor.send(SCI_ADDSELECTION,                4, 4);
    editor.send(SCI_SETMAINSELECTION,            1);
    QInputMethodEvent composing(QStringLiteral("XY"), {
        {QInputMethodEvent::Cursor, 1, 1, {}},
    });
    editor.deliver_input_method(&composing);
    SQ_EXPECT(text_of(editor) == QStringLiteral("aXYb cXYd"));
    expect_ime_context(editor, QStringLiteral("ab cd"), 4, 4, 4);

    QInputMethodEvent cancel;
    editor.deliver_input_method(&cancel);
    SQ_EXPECT(text_of(editor) == QStringLiteral("ab cd"));
    expect_ime_context(editor, QStringLiteral("ab cd"), 4, 4, 4);
}

void test_ime_queries_with_adjacent_overtype_carets()
{
    for (const int secondary : {-1, 0, 1}) {
        for (const int cursor : {0, 1}) {
            Event_editor editor;
            editor.setWidth(640);
            editor.setHeight(240);
            editor.setProperty("text", QStringLiteral("abcd"));
            editor.send(SCI_SETOVERTYPE, 1);
            if (secondary < 0) {
                editor.send(SCI_SETSEL, 2, 2);
            }
            else {
                editor.send(SCI_SETMULTIPLESELECTION,         1);
                editor.send(SCI_SETADDITIONALSELECTIONTYPING, 1);
                editor.send(SCI_SETSEL,                      secondary, secondary);
                editor.send(SCI_ADDSELECTION,                2, 2);
                editor.send(SCI_SETMAINSELECTION,            1);
            }
            QInputMethodEvent composing(QStringLiteral("X"), {
                {QInputMethodEvent::Cursor, cursor, 1, {}},
            });
            editor.deliver_input_method(&composing);
            expect_ime_context(editor, QStringLiteral("abcd"), 2, 2, 2);

            // Both ends of the main preedit map to its logical origin,
            // even when the start also ends a secondary overtype preedit.
            for (const Scintilla::Position position : {2, 3}) {
                const QPointF point(
                    editor.send(SCI_POINTXFROMPOSITION, 0, position),
                    editor.send(SCI_POINTYFROMPOSITION, 0, position) + 1);
                SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition, point).toInt() == 2);
            }
            const QRectF caret = editor.query_input_method(Qt::ImCursorRectangle).toRectF();
            SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition, caret.center()).toInt() == 2);
            const QPointF end_point(
                editor.send(SCI_POINTXFROMPOSITION, 0, 4),
                editor.send(SCI_POINTYFROMPOSITION, 0, 4) + 1);
            SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition, end_point).toInt() == 4);

            QInputMethodEvent cancel;
            editor.deliver_input_method(&cancel);
            SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
            expect_ime_context(editor, QStringLiteral("abcd"), 2, 2, 2);
            if (secondary < 0) {
                expect_ime_carets(editor, {2}, 0);
            }
            else {
                expect_ime_carets(editor, {secondary, 2}, 1);
            }
        }
    }
}

void test_ime_native_selection_restored_before_next_event()
{
    struct native_ime_case_t
    {
        const char* name;
        const char* text;
        const char* committed;
        const char* continued;
        const char* commit;
        const char* commit_continued;
        int first_anchor;
        int first_caret;
        int second_anchor;
        int second_caret;
        int first_virtual;
        int second_virtual;
        int first_restored;
        int second_restored;
    };
    // Native selection removal and virtual-space realization precede the
    // tentative boundary, so cancellation keeps those committed edits.
    const native_ime_case_t cases[] = {
        {"carets", "abcd", "abcd", "aYYd", "aZZd", "aZYY",
            1, 1, 2, 2, 0, 0, 1, 2},
        {"selected text", "abcdef", "acef", "aYYf", "aZZf", "aZYY",
            1, 2, 3, 4, 0, 0, 1, 2},
        {"virtual space", "a", "a  ", "a YY", "a ZZ", "a ZYY",
            1, 1, 1, 1, 1, 2, 2, 3},
    };
    struct next_event_t
    {
        bool commit;
        bool preedit;
        bool selection;
    };
    const next_event_t next_events[] = {
        {false, false, false},
        {false, true,  false},
        {true,  false, false},
        {true,  true,  false},
        {true,  false, true},
    };
    for (const native_ime_case_t& test : cases) {
        for (const int main : {0, 1}) {
            for (const next_event_t& next : next_events) {
                const int failures_before = g_failures;
                Event_editor editor;
                editor.setWidth(640);
                editor.setHeight(240);
                editor.setProperty("text", QString::fromLatin1(test.text));
                editor.send(SCI_SETOVERTYPE,                  1);
                editor.send(SCI_SETMULTIPLESELECTION,         1);
                editor.send(SCI_SETADDITIONALSELECTIONTYPING, 1);
                editor.send(SCI_SETVIRTUALSPACEOPTIONS,       SCVS_USERACCESSIBLE);
                editor.send(SCI_SETSEL, test.first_anchor, test.first_caret);
                editor.send(SCI_SETSELECTIONNCARETVIRTUALSPACE,  0, test.first_virtual);
                editor.send(SCI_SETSELECTIONNANCHORVIRTUALSPACE, 0, test.first_virtual);
                editor.send(SCI_ADDSELECTION, test.second_caret, test.second_anchor);
                editor.send(SCI_SETSELECTIONNCARETVIRTUALSPACE,  1, test.second_virtual);
                editor.send(SCI_SETSELECTIONNANCHORVIRTUALSPACE, 1, test.second_virtual);
                editor.send(SCI_SETMAINSELECTION, main);

                QInputMethodEvent composing(QStringLiteral("X"), {
                    {QInputMethodEvent::Cursor, 0, 1, {}},
                });
                editor.deliver_input_method(&composing);
                const int original_main = main == 0 ? test.first_restored : test.second_restored;
                expect_ime_context(
                    editor, QString::fromLatin1(test.committed), original_main, original_main, original_main);

                QList<QInputMethodEvent::Attribute> attributes;
                if (next.preedit) {
                    attributes.append({QInputMethodEvent::Cursor, 0, 1, {}});
                }
                if (next.selection) {
                    attributes.append({QInputMethodEvent::Selection, 0, 0, {}});
                }
                QInputMethodEvent continued(next.preedit ? QStringLiteral("Y") : QString(), attributes);
                if (next.commit) {
                    continued.setCommitString(QStringLiteral("Z"));
                }
                editor.deliver_input_method(&continued);
                SQ_EXPECT(continued.isAccepted());
                const QString committed = QString::fromLatin1(next.commit ? test.commit : test.committed);
                const QString visible = next.preedit
                    ? QString::fromLatin1(next.commit ? test.commit_continued : test.continued)
                    : committed;
                SQ_EXPECT(text_of(editor) == visible);
                const int first_caret  = next.selection && main == 0 ? 0 : test.first_restored + next.commit;
                const int second_caret = next.selection && main == 1 ? 0 : test.second_restored + next.commit;
                const int main_caret   = main == 0 ? first_caret : second_caret;
                expect_ime_context(editor, committed, main_caret, main_caret, main_caret);

                QInputMethodEvent cancel;
                editor.deliver_input_method(&cancel);
                SQ_EXPECT(text_of(editor) == committed);
                expect_ime_context(editor, committed, main_caret, main_caret, main_caret);
                expect_ime_carets(editor, {first_caret, second_caret}, main);
                if (g_failures != failures_before) {
                    std::fprintf(stderr, "IME restoration case=%s main=%d commit=%d preedit=%d selection=%d\n",
                        test.name, main, next.commit, next.preedit, next.selection);
                }
            }
        }
    }
}

void test_ime_replacement_ranges()
{
    struct Replacement_case
    {
        QString text;
        Scintilla::Position caret;
        QString commit;
        int start;
        int length;
        QString expected;
        Scintilla::Position byte_position;
        Scintilla::Position deleted_bytes;
    };
    const Replacement_case cases[] = {
        {QStringLiteral("teh"), 3, QStringLiteral("the"), -3, 3, QStringLiteral("the"), 0, 3},
        {QStringLiteral("abc"), 3, {}, -1, 1, QStringLiteral("ab"), 2, 1},
        {QStringLiteral("ac"), 0, QStringLiteral("b"), 1, 0, QStringLiteral("abc"), 1, 0},
        {QStringLiteral("abcd"), 2, QStringLiteral("Z"), -1, 2, QStringLiteral("aZd"), 1, 2},
        {QString::fromUcs4(U"\u00E9\U0001F600x"), 6, QStringLiteral("Z"), -2, 2,
            QString::fromUcs4(U"\u00E9Zx"), 2, 4},
        {QString::fromUcs4(U"\u00E9\U0001F600x"), 2, QStringLiteral("q"), 2, 1,
            QString::fromUcs4(U"\u00E9\U0001F600q"), 6, 1},
        {QString::fromUcs4(U"t\u00E9"), 3, QString::fromUcs4(U"\U0001F600"), -1, 1,
            QString::fromUcs4(U"t\U0001F600"), 1, 2},
    };
    // Qt measures replacement offsets in UTF-16 and excludes the old preedit,
    // even when the IME caret is in the middle of that tentative text.
    for (const bool handled : {false, true}) {
        for (const bool composing : {false, true}) {
            for (const Replacement_case& test : cases) {
                Event_editor editor;
                editor.setProperty("text", test.text);
                editor.send(SCI_SETSEL, test.caret, test.caret);
                Ime_edits observed;
                if (handled) {
                    observe_ime_edits(editor, observed);
                }
                if (composing) {
                    QInputMethodEvent preedit(QStringLiteral("candidate"), {
                        {QInputMethodEvent::Cursor, 2, 1, {}},
                    });
                    editor.deliver_input_method(&preedit);
                }

                QInputMethodEvent commit;
                commit.setCommitString(test.commit, test.start, test.length);
                editor.deliver_input_method(&commit);
                SQ_EXPECT(commit.isAccepted());
                SQ_EXPECT(text_of(editor) == test.expected);
                if (handled) {
                    SQ_EXPECT(observed.calls == 1);
                    SQ_EXPECT(observed.replacements.size() == 1);
                    if (observed.replacements.size() == 1) {
                        const auto& replacement = observed.replacements.front();
                        SQ_EXPECT(replacement.position == test.byte_position);
                        SQ_EXPECT(replacement.deleted_length == test.deleted_bytes);
                        SQ_EXPECT(replacement.inserted_text == test.commit.toUtf8());
                    }
                }

                editor.set_edit_handler({});
                editor.send(SCI_UNDO);
                SQ_EXPECT(text_of(editor) == test.text);
                editor.send(SCI_REDO);
                SQ_EXPECT(text_of(editor) == test.expected);
            }
        }
    }
}

void test_ime_selection_and_replacement_are_one_transaction()
{
    for (const bool handled : {false, true}) {
        for (const bool backward_selection : {false, true}) {
            Event_editor editor;
            editor.setProperty("text", QStringLiteral("abcdef"));
            editor.send(SCI_SETSEL, backward_selection ? 4 : 2, backward_selection ? 2 : 4);
            Ime_edits observed;
            if (handled) {
                editor.set_edit_handler(
                    [&](const ScintillaQuick_edit_transaction& transaction) {
                        // Selection removal and replacement must both wait for
                        // the model's decision, with ordered post-edit offsets.
                        SQ_EXPECT(text_of(editor) == QStringLiteral("abcdef"));
                        SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 2);
                        SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 4);
                        ++observed.calls;
                        observed.replacements.assign(
                            transaction.replacements.begin(),
                            transaction.replacements.end());
                        return apply_exactly(transaction);
                    });
            }
            QInputMethodEvent commit;
            commit.setCommitString(QStringLiteral("X"), -1, 2);
            editor.deliver_input_method(&commit);
            SQ_EXPECT(text_of(editor) == QStringLiteral("aXf"));
            if (handled) {
                SQ_EXPECT(observed.calls == 1);
                SQ_EXPECT(observed.replacements.size() == 2);
                if (observed.replacements.size() == 2) {
                    SQ_EXPECT(observed.replacements[0].position == 2);
                    SQ_EXPECT(observed.replacements[0].deleted_length == 2);
                    SQ_EXPECT(observed.replacements[0].inserted_text.isEmpty());
                    SQ_EXPECT(observed.replacements[1].position == 1);
                    SQ_EXPECT(observed.replacements[1].deleted_length == 2);
                    SQ_EXPECT(observed.replacements[1].inserted_text == QByteArray("X"));
                }
            }
            editor.set_edit_handler({});
            editor.send(SCI_UNDO);
            SQ_EXPECT(text_of(editor) == QStringLiteral("abcdef"));
        }
    }
}

void test_ime_commit_continues_preedit()
{
    const QString next_preedit = QString::fromUcs4(U"\U0001F600Y");
    for (const bool handled : {false, true}) {
        for (const bool composing : {false, true}) {
            Event_editor editor;
            editor.setProperty("text", QStringLiteral("A"));
            editor.send(SCI_SETSEL, 1, 1);
            Ime_edits observed;
            if (handled) {
                observe_ime_edits(editor, observed);
            }
            if (composing) {
                QInputMethodEvent preedit(QStringLiteral("old"), {});
                editor.deliver_input_method(&preedit);
            }
            QInputMethodEvent continued(next_preedit, {
                {QInputMethodEvent::Cursor, 2, 1, {}},
            });
            continued.setCommitString(QStringLiteral("B"));
            editor.deliver_input_method(&continued);
            SQ_EXPECT(continued.isAccepted());
            SQ_EXPECT(text_of(editor) == QStringLiteral("AB") + next_preedit);
            SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 6);
            expect_ime_context(editor, QStringLiteral("AB"), 2, 2, 2);
            if (handled) {
                SQ_EXPECT(observed.calls == 1);
                SQ_EXPECT(observed.replacements.size() == 1);
                if (observed.replacements.size() == 1) {
                    SQ_EXPECT(observed.replacements.front().inserted_text == QByteArray("B"));
                }
            }

            QInputMethodEvent cancel;
            editor.deliver_input_method(&cancel);
            SQ_EXPECT(text_of(editor) == QStringLiteral("AB"));
            SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 2);
            editor.set_edit_handler({});
            editor.send(SCI_UNDO);
            SQ_EXPECT(text_of(editor) == QStringLiteral("A"));
            editor.send(SCI_REDO);
            SQ_EXPECT(text_of(editor) == QStringLiteral("AB"));
        }
    }
}

void test_ime_replacement_continues_preedit()
{
    for (const bool handled : {false, true}) {
        for (const bool delete_only : {false, true}) {
            Event_editor editor;
            editor.setProperty("text", QStringLiteral("teh!"));
            editor.send(SCI_SETSEL, 3, 3);
            Ime_edits observed;
            if (handled) {
                observe_ime_edits(editor, observed);
            }
            QInputMethodEvent continued(QStringLiteral("next"), {});
            continued.setCommitString(
                delete_only ? QString() : QStringLiteral("the"),
                delete_only ? -1 : -3,
                delete_only ? 1 : 3);
            editor.deliver_input_method(&continued);
            SQ_EXPECT(text_of(editor) == (delete_only ? QStringLiteral("tenext!") : QStringLiteral("thenext!")));

            QInputMethodEvent cancel;
            editor.deliver_input_method(&cancel);
            SQ_EXPECT(text_of(editor) == (delete_only ? QStringLiteral("te!") : QStringLiteral("the!")));
            editor.set_edit_handler({});
            editor.send(SCI_UNDO);
            SQ_EXPECT(text_of(editor) == QStringLiteral("teh!"));
        }
    }
}

void test_ime_selection_attribute_follows_commit()
{
    struct Selection_case
    {
        int start;
        int length;
        QString composing_text;
    };
    for (const bool handled : {false, true}) {
        for (const bool unicode : {false, true}) {
            const QString commit_text = unicode
                ? QString::fromUcs4(U"\U0001F600")
                : QStringLiteral("B");
            const int commit_length      = commit_text.size();
            const QString committed_text = QStringLiteral("a") + commit_text + QStringLiteral("c");
            const Selection_case cases[] = {
                {2 + commit_length, 0, committed_text + QStringLiteral("Y")},
                {1, commit_length, QStringLiteral("a") + commit_text + QStringLiteral("Yc")},
                {1 + commit_length, -commit_length, QStringLiteral("aY") + commit_text + QStringLiteral("c")},
            };
            for (const Selection_case& test : cases) {
                for (const bool change_preedit : {false, true}) {
                    Event_editor editor;
                    editor.setProperty("text", QStringLiteral("ac"));
                    editor.send(SCI_SETSEL, 1, 1);
                    editor.send(SCI_EMPTYUNDOBUFFER);
                    Ime_edits observed;
                    if (handled) {
                        observe_ime_edits(editor, observed);
                    }
                    QInputMethodEvent continued(QStringLiteral("Y"), {
                        {QInputMethodEvent::Selection, test.start, test.length, {}},
                        {QInputMethodEvent::Cursor, 1, 1, {}},
                    });
                    continued.setCommitString(commit_text);
                    editor.deliver_input_method(&continued);
                    SQ_EXPECT(text_of(editor) == test.composing_text);
                    const int logical_caret = test.start + test.length;
                    const QString selected  = test.length != 0 ? commit_text : QString();
                    expect_ime_context(
                        editor, committed_text, logical_caret, test.start, logical_caret, selected);

                    // Updating only the preedit cursor must not consume the
                    // surrounding selection established by the previous event.
                    QInputMethodEvent unchanged(QStringLiteral("Y"), {
                        {QInputMethodEvent::Cursor, 0, 1, {}},
                    });
                    editor.deliver_input_method(&unchanged);
                    SQ_EXPECT(text_of(editor) == test.composing_text);
                    expect_ime_context(
                        editor, committed_text, logical_caret, test.start, logical_caret, selected);
                    if (handled) {
                        SQ_EXPECT(observed.calls == 1);
                    }

                    const bool has_selection = test.length != 0;
                    if (change_preedit) {
                        QInputMethodEvent changed(QStringLiteral("Z"), {
                            {QInputMethodEvent::Cursor, 1, 1, {}},
                        });
                        editor.deliver_input_method(&changed);
                        SQ_EXPECT(text_of(editor) == (has_selection
                            ? QStringLiteral("aZc")
                            : committed_text + QStringLiteral("Z")));
                    }

                    // A changed/cancelled preedit removes the still-active
                    // surrounding selection as its own committed edit.
                    QInputMethodEvent cancel;
                    editor.deliver_input_method(&cancel);
                    SQ_EXPECT(text_of(editor) == (has_selection ? QStringLiteral("ac") : committed_text));
                    const int caret = has_selection ? 1 : test.start;
                    SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition).toInt() == caret);
                    SQ_EXPECT(editor.query_input_method(Qt::ImAnchorPosition).toInt() == caret);
                    if (handled) {
                        SQ_EXPECT(observed.calls == (has_selection ? 2 : 1));
                        if (has_selection) {
                            SQ_EXPECT(observed.replacements.size() == 1);
                            SQ_EXPECT(observed.replacements.front().position == 1);
                            SQ_EXPECT(observed.replacements.front().deleted_length == commit_text.toUtf8().size());
                            SQ_EXPECT(observed.replacements.front().inserted_text.isEmpty());
                        }
                    }
                    editor.set_edit_handler({});
                    if (has_selection) {
                        editor.send(SCI_UNDO);
                        SQ_EXPECT(text_of(editor) == committed_text);
                        SQ_EXPECT(editor.send(SCI_CANUNDO) != 0);
                    }
                    editor.send(SCI_UNDO);
                    SQ_EXPECT(text_of(editor) == QStringLiteral("ac"));
                    SQ_EXPECT(editor.send(SCI_CANUNDO) == 0);
                    editor.send(SCI_REDO);
                    SQ_EXPECT(text_of(editor) == committed_text);
                    if (has_selection) {
                        editor.send(SCI_REDO);
                        SQ_EXPECT(text_of(editor) == QStringLiteral("ac"));
                    }
                }
            }
        }
    }
}

void test_ime_surrounding_selection_handler_dispositions()
{
    for (const bool backward : {false, true}) {
        for (const auto disposition : {
                ScintillaQuick_edit_disposition::DECLINED,
                ScintillaQuick_edit_disposition::REJECTED,
                ScintillaQuick_edit_disposition::HANDLED})
        {
            Event_editor editor;
            editor.setProperty("text", QStringLiteral("ac"));
            editor.send(SCI_SETSEL, 1, 1);
            editor.send(SCI_EMPTYUNDOBUFFER);
            editor.set_edit_handler(apply_exactly);
            QInputMethodEvent continued(QStringLiteral("Y"), {
                {QInputMethodEvent::Selection, backward ? 2 : 1, backward ? -1 : 1, {}},
                {QInputMethodEvent::Cursor, 1, 1, {}},
            });
            continued.setCommitString(QStringLiteral("B"));
            editor.deliver_input_method(&continued);
            SQ_EXPECT(text_of(editor) == (backward ? QStringLiteral("aYBc") : QStringLiteral("aBYc")));

            int calls = 0;
            editor.set_edit_handler(
                [&](const ScintillaQuick_edit_transaction& transaction) {
                    ++calls;
                    SQ_EXPECT(text_of(editor) == QStringLiteral("aBc"));
                    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == (backward ? 1 : 2));
                    SQ_EXPECT(editor.send(SCI_GETANCHOR) == (backward ? 2 : 1));
                    SQ_EXPECT(transaction.replacements.size() == 1);
                    SQ_EXPECT(transaction.replacements.front().position == 1);
                    SQ_EXPECT(transaction.replacements.front().deleted_length == 1);
                    SQ_EXPECT(transaction.replacements.front().inserted_text.isEmpty());
                    return ScintillaQuick_edit_result{disposition, {}};
                });
            QInputMethodEvent cancel;
            editor.deliver_input_method(&cancel);
            SQ_EXPECT(cancel.isAccepted());
            SQ_EXPECT(calls == 1);
            if (disposition == ScintillaQuick_edit_disposition::DECLINED) {
                SQ_EXPECT(text_of(editor) == QStringLiteral("ac"));
                SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 1);
                SQ_EXPECT(editor.send(SCI_GETANCHOR) == 1);
            }
            else {
                // A rejection or external HANDLED result does not authorize
                // native deletion of the committed surrounding text.
                SQ_EXPECT(text_of(editor) == QStringLiteral("aBc"));
                SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == (backward ? 1 : 2));
                SQ_EXPECT(editor.send(SCI_GETANCHOR) == (backward ? 2 : 1));
            }
            SQ_EXPECT(editor.send(SCI_GETSTATUS) ==
                (disposition == ScintillaQuick_edit_disposition::REJECTED ? SC_STATUS_FAILURE : SC_STATUS_OK));
            editor.set_edit_handler({});
            editor.send(SCI_UNDO);
            SQ_EXPECT(text_of(editor) == (disposition == ScintillaQuick_edit_disposition::DECLINED
                ? QStringLiteral("aBc")
                : QStringLiteral("ac")));
        }
    }
}

void test_ime_changed_preedit_consumes_selection_before_new_selection()
{
    // Qt consumes the previous surrounding selection before applying a new
    // Selection attribute. Both ranges therefore address different documents.
    for (const int handler_mode : {0, 1, 2}) {
        for (const bool unicode : {false, true}) {
            Event_editor editor;
            editor.setProperty("text", QStringLiteral("AB"));
            editor.send(SCI_SETSEL, 2, 2);
            editor.send(SCI_EMPTYUNDOBUFFER);
            int calls = 0;
            if (handler_mode != 0) {
                editor.set_edit_handler(
                    [&](const ScintillaQuick_edit_transaction& transaction) {
                        ++calls;
                        if (handler_mode == 1) {
                            return apply_exactly(transaction);
                        }
                        return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::DECLINED, {}};
                    });
            }
            const QString first_preedit = unicode ? QString::fromUcs4(U"\u00E9") : QStringLiteral("n");
            const QString next_preedit  = unicode ? QString::fromUcs4(U"\u03BB") : QStringLiteral("nn");
            QInputMethodEvent first(first_preedit, {{QInputMethodEvent::Selection, 0, 1, {}}});
            first.setCommitString(QStringLiteral("C"));
            QCoreApplication::sendEvent(&editor, &first);
            SQ_EXPECT(text_of(editor) == QStringLiteral("A") + first_preedit + QStringLiteral("BC"));

            QInputMethodEvent next(next_preedit, {{QInputMethodEvent::Selection, 1, 0, {}}});
            QCoreApplication::sendEvent(&editor, &next);
            SQ_EXPECT(text_of(editor) == QStringLiteral("B") + next_preedit + QStringLiteral("C"));
            SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 1);
            SQ_EXPECT(calls == (handler_mode == 0 ? 0 : 2));

            QInputMethodEvent cancel;
            QCoreApplication::sendEvent(&editor, &cancel);
            SQ_EXPECT(text_of(editor) == QStringLiteral("BC"));
            SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 1);
            editor.set_edit_handler({});
            editor.send(SCI_UNDO);
            SQ_EXPECT(text_of(editor) == QStringLiteral("ABC"));
            editor.send(SCI_UNDO);
            SQ_EXPECT(text_of(editor) == QStringLiteral("AB"));
            SQ_EXPECT(editor.send(SCI_CANUNDO) == 0);
        }
    }
}

void test_ime_deletion_preserves_composition_origin()
{
    struct Deletion_case
    {
        QString text;
        Scintilla::Position caret;
        int start;
        int length;
        QString committed_text;
        QString composing_text;
        Scintilla::Position origin;
    };
    const Deletion_case cases[] = {
        {QStringLiteral("abcdef"), 6, -4, 1, QStringLiteral("abdef"), QStringLiteral("abdefY"), 5},
        {QStringLiteral("abcdef"), 1, 2, 1, QStringLiteral("abcef"), QStringLiteral("aYbcef"), 1},
        {QString::fromUcs4(U"\u00E9\U0001F600abc"), 9, -5, 2,
            QString::fromUcs4(U"\u00E9abc"), QString::fromUcs4(U"\u00E9abcY"), 5},
    };
    // QWidgetLineControl (Qt 6.12) restores the translated original cursor for
    // an empty commit. It does not retain the deletion cursor as the IME origin.
    for (const bool handled : {false, true}) {
        for (const bool composing : {false, true}) {
            for (const Deletion_case& test : cases) {
                Event_editor editor;
                editor.setProperty("text", test.text);
                editor.send(SCI_SETSEL, test.caret, test.caret);
                Ime_edits observed;
                if (handled) {
                    // The model callback owns the surviving composition origin.
                    observe_ime_edits(editor, observed);
                }
                if (composing) {
                    QInputMethodEvent previous(QStringLiteral("old"), {});
                    editor.deliver_input_method(&previous);
                }
                QInputMethodEvent continued(QStringLiteral("Y"), {
                    {QInputMethodEvent::Cursor, 1, 1, {}},
                });
                continued.setCommitString({}, test.start, test.length);
                editor.deliver_input_method(&continued);
                SQ_EXPECT(text_of(editor) == test.composing_text);
                SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == test.origin + 1);

                QInputMethodEvent cancel;
                editor.deliver_input_method(&cancel);
                SQ_EXPECT(text_of(editor) == test.committed_text);
                SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == test.origin);
                if (handled) {
                    SQ_EXPECT(observed.calls == 1);
                }
                editor.set_edit_handler({});
                editor.send(SCI_UNDO);
                SQ_EXPECT(text_of(editor) == test.text);
            }
        }
    }

    Event_editor externally_handled;
    externally_handled.setProperty("text", QStringLiteral("abcdef"));
    externally_handled.send(SCI_SETSEL, 6, 6);
    externally_handled.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::HANDLED, {}};
        });
    QInputMethodEvent external_commit;
    external_commit.setCommitString({}, -4, 1);
    externally_handled.deliver_input_method(&external_commit);
    SQ_EXPECT(text_of(externally_handled) == QStringLiteral("abcdef"));
    SQ_EXPECT(externally_handled.send(SCI_GETCURRENTPOS) == 6);
}

void test_ime_handled_deletion_preserves_projected_selection()
{
    // A merge pane retains an alignment row after deleting a source line, so
    // its callback maps the surviving caret into a different byte layout.
    Event_editor editor;
    editor.setProperty("text", QStringLiteral("A\nB\nC"));
    editor.send(SCI_SETSEL, 5, 5);
    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction& transaction) {
            SQ_EXPECT(transaction.replacements.size() == 1);
            const auto& replacement = transaction.replacements.front();
            SQ_EXPECT(replacement.position == 2);
            SQ_EXPECT(replacement.deleted_length == 2);
            SQ_EXPECT(replacement.inserted_text.isEmpty());
            return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::HANDLED,
                [](ScintillaQuick_item& target) {
                    target.setProperty("text", QStringLiteral("A\n\nC"));
                    target.send(SCI_SETSEL, 4, 4);
                }};
        });
    QInputMethodEvent deletion(QStringLiteral("Y"), {});
    deletion.setCommitString({}, -3, 2);
    QCoreApplication::sendEvent(&editor, &deletion);
    SQ_EXPECT(text_of(editor) == QStringLiteral("A\n\nCY"));
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 4);

    QInputMethodEvent cancel;
    QCoreApplication::sendEvent(&editor, &cancel);
    SQ_EXPECT(text_of(editor) == QStringLiteral("A\n\nC"));
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 4);
}

void test_ime_selection_attribute_preserves_direction()
{
    for (const bool handled : {false, true}) {
        for (const bool unicode : {false, true}) {
            for (const bool backward : {false, true}) {
                Event_editor editor;
                editor.setProperty("text", unicode
                    ? QString::fromUcs4(U"\u00E9\U0001F600x")
                    : QStringLiteral("abcd"));
                Ime_edits observed;
                if (handled) {
                    observe_ime_edits(editor, observed);
                }
                QInputMethodEvent selection({}, {
                    {QInputMethodEvent::Selection, backward ? 3 : 1, backward ? -2 : 2, {}},
                });
                editor.deliver_input_method(&selection);
                SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition).toInt() == (backward ? 1 : 3));
                SQ_EXPECT(editor.query_input_method(Qt::ImAnchorPosition).toInt() == (backward ? 3 : 1));
                SQ_EXPECT(observed.calls == 0);
            }
        }
    }
}

void test_ime_explicit_replacement_handler_dispositions()
{
    for (const auto disposition : {
            ScintillaQuick_edit_disposition::DECLINED,
            ScintillaQuick_edit_disposition::REJECTED})
    {
        Event_editor editor;
        editor.setProperty("text", QStringLiteral("abcdef"));
        editor.send(SCI_SETSEL, 2, 4);
        editor.send(SCI_SETOVERTYPE, 1);
        int calls = 0;
        editor.set_edit_handler(
            [&](const ScintillaQuick_edit_transaction& transaction) {
                ++calls;
                SQ_EXPECT(text_of(editor) == QStringLiteral("abcdef"));
                SQ_EXPECT(transaction.replacements.size() == 2);
                return ScintillaQuick_edit_result{disposition, {}};
            });
        QInputMethodEvent commit;
        commit.setCommitString(QStringLiteral("X"), -1, 2);
        editor.deliver_input_method(&commit);
        SQ_EXPECT(commit.isAccepted());
        SQ_EXPECT(calls == 1);
        SQ_EXPECT(editor.send(SCI_GETOVERTYPE) == 1);
        if (disposition == ScintillaQuick_edit_disposition::REJECTED) {
            SQ_EXPECT(text_of(editor) == QStringLiteral("abcdef"));
            SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 2);
            SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 4);
            SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
        }
        else {
            SQ_EXPECT(text_of(editor) == QStringLiteral("aXf"));
            editor.set_edit_handler({});
            editor.send(SCI_UNDO);
            SQ_EXPECT(text_of(editor) == QStringLiteral("abcdef"));
        }
    }
}

void test_ime_replacement_respects_readonly_and_protected_text()
{
    for (const bool handled : {false, true}) {
        for (const bool readonly : {false, true}) {
            Event_editor editor;
            editor.setProperty("text", QStringLiteral("abcd"));
            editor.send(SCI_SETSEL, 3, 3);
            if (readonly) {
                editor.setProperty("readonly", true);
            }
            else {
                // The replacement reaches protected text outside the caret's
                // empty selection, so checking only the selection is insufficient.
                editor.send(SCI_STYLESETCHANGEABLE, 1, 0);
                editor.send(SCI_STARTSTYLING, 1);
                editor.send(SCI_SETSTYLING, 1, 1);
                editor.query_input_method(Qt::ImFont);
            }
            Ime_edits observed;
            if (handled) {
                observe_ime_edits(editor, observed);
            }
            QInputMethodEvent commit;
            commit.setCommitString(QStringLiteral("X"), -2, 1);
            editor.deliver_input_method(&commit);
            SQ_EXPECT(commit.isAccepted());
            SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
            SQ_EXPECT(observed.calls == 0);
            if (!readonly) {
                SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
            }
        }
    }
}

void test_clipboard_and_drop_ingress()
{
    Event_editor editor;
    editor.setProperty("text", QStringLiteral("ac"));
    editor.send(SCI_SETSEL, 1, 1);
    QGuiApplication::clipboard()->setText(QStringLiteral("b"));

    std::vector<ScintillaQuick_edit_replacement> observed;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            observed.push_back(transaction.replacements.front());
            return apply_exactly(transaction);
        });
    editor.send(SCI_PASTE);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abc"));
    SQ_EXPECT(observed.size() == 1);
    SQ_EXPECT(observed.front().position == 1);
    SQ_EXPECT(observed.front().inserted_text == QByteArray("b"));

    editor.send(SCI_SETSEL, 0, 1);
    editor.send(SCI_CUT);
    SQ_EXPECT(text_of(editor) == QStringLiteral("bc"));
    SQ_EXPECT(QGuiApplication::clipboard()->text() == QStringLiteral("a"));

    QMimeData mime_data;
    mime_data.setText(QStringLiteral("z"));
    QDropEvent drop(
        QPointF(0.0, 0.0),
        Qt::CopyAction,
        &mime_data,
        Qt::LeftButton,
        Qt::NoModifier);
    editor.deliver_drop(&drop);
    SQ_EXPECT(drop.isAccepted());
    SQ_EXPECT(observed.size() == 3);
    SQ_EXPECT(observed.back().inserted_text == QByteArray("z"));

    Event_editor eol_editor;
    eol_editor.setProperty("text", QStringLiteral("x"));
    eol_editor.send(SCI_SETEOLMODE, SC_EOL_LF);
    ScintillaQuick_edit_replacement observed_drop;
    eol_editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            observed_drop = transaction.replacements.front();
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::REJECTED,
                {}};
        });
    QMimeData cross_eol_mime_data;
    cross_eol_mime_data.setText(QStringLiteral("a\r\nb"));
    QDropEvent cross_eol_drop(
        QPointF(0.0, 0.0),
        Qt::CopyAction,
        &cross_eol_mime_data,
        Qt::LeftButton,
        Qt::NoModifier);
    eol_editor.deliver_drop(&cross_eol_drop);
    SQ_EXPECT(!cross_eol_drop.isAccepted());
    SQ_EXPECT(observed_drop.inserted_text == QByteArray("a\nb"));
    SQ_EXPECT(text_of(eol_editor) == QStringLiteral("x"));
}

void test_cut_clipboard_projection()
{
    enum class Cut_route
    {
        COMMAND,
        KEYBOARD,
        CONTEXT_MENU,
    };
    enum class Handler_mode
    {
        ABSENT,
        HANDLED,
        DECLINED,
        REJECTED,
    };
    using Disposition = ScintillaQuick_edit_disposition;

    for (const auto route : {Cut_route::COMMAND, Cut_route::KEYBOARD, Cut_route::CONTEXT_MENU}) {
        for (const auto mode : {
                 Handler_mode::ABSENT, Handler_mode::HANDLED,
                 Handler_mode::DECLINED, Handler_mode::REJECTED})
        {
            for (const bool reverse_selection : {false, true}) {
                ScintillaQuick_item editor;
                editor.setProperty("text", QStringLiteral("a\n"));
                editor.send(SCI_EMPTYUNDOBUFFER);
                editor.sends(SCI_APPENDTEXT, 3, "foo");
                editor.send(SCI_SETSEL, reverse_selection ? 5 : 2, reverse_selection ? 2 : 5);
                QClipboard* clipboard = QGuiApplication::clipboard();
                clipboard->setText(QStringLiteral("previous clipboard"));

                int copy_callbacks = 0;
                QObject::connect(&editor, &ScintillaQuick_item::aboutToCopy, &editor, [
                        &editor,
                        &copy_callbacks
                    ](
                        QMimeData* data)
                    {
                        ++copy_callbacks;
                        SQ_EXPECT(text_of(editor) == QStringLiteral("a\nfoo"));
                        SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 2);
                        SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 5);
                        SQ_EXPECT(data->text() == QStringLiteral("foo"));
                        data->setText(QStringLiteral("source:") + data->text());
                        data->setData(QStringLiteral("application/x-cut-source"), QByteArray("source metadata"));
                    });

                if (mode != Handler_mode::ABSENT) {
                    editor.set_edit_handler([
                            mode,
                            clipboard
                        ](
                            const ScintillaQuick_edit_transaction& transaction)
                        {
                            SQ_EXPECT(transaction.replacements.size() == 1);
                            SQ_EXPECT(transaction.replacements.front().position == 2);
                            SQ_EXPECT(transaction.replacements.front().deleted_length == 3);
                            SQ_EXPECT(transaction.replacements.front().inserted_text.isEmpty());
                            if (mode != Handler_mode::HANDLED) {
                                return ScintillaQuick_edit_result{
                                    mode == Handler_mode::REJECTED ? Disposition::REJECTED : Disposition::DECLINED,
                                    {}};
                            }
                            auto result = apply_exactly(transaction);
                            result.apply = [
                                    clipboard,
                                    apply = std::move(result.apply)
                                ](
                                    ScintillaQuick_item& target)
                                {
                                    SQ_EXPECT(clipboard->text() == QStringLiteral("previous clipboard"));
                                    apply(target);
                                };
                            return result;
                        });
                }

                switch (route) {
                    case Cut_route::KEYBOARD: {
                        // Qt Quick delivers key events in their accepted state.
                        QKeyEvent event(QEvent::KeyPress, Qt::Key_X, Qt::ControlModifier);
                        QGuiApplication::sendEvent(&editor, &event);
                        SQ_EXPECT(event.isAccepted());
                        break;
                    }
                    case Cut_route::CONTEXT_MENU:
                        editor.cmdContextMenu(12); // Scintilla's Cut menu command ID.
                        break;
                    default:
                        editor.send(SCI_CUT);
                        break;
                }

                const bool rejected = mode == Handler_mode::REJECTED;
                SQ_EXPECT(text_of(editor) == (rejected ? QStringLiteral("a\nfoo") : QStringLiteral("a\n")));
                SQ_EXPECT(copy_callbacks == (rejected ? 0 : 1));
                SQ_EXPECT(clipboard->text() == (rejected ?
                    QStringLiteral("previous clipboard") : QStringLiteral("source:foo")));
                SQ_EXPECT(editor.send(SCI_GETANCHOR) == (rejected && reverse_selection ? 5 : 2));
                SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == (rejected && !reverse_selection ? 5 : 2));
                if (rejected) {
                    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
                }
                else {
                    SQ_EXPECT(clipboard->mimeData()->data(QStringLiteral("application/x-cut-source")) ==
                        QByteArray("source metadata"));
                }

                // Native undo must retain the preceding insertion on rejection,
                // and an accepted Cut must undo separately from that insertion.
                editor.set_edit_handler({});
                SQ_EXPECT(editor.send(SCI_CANUNDO) != 0);
                editor.send(SCI_UNDO);
                SQ_EXPECT(text_of(editor) == (rejected ? QStringLiteral("a\n") : QStringLiteral("a\nfoo")));
                editor.send(SCI_REDO);
                SQ_EXPECT(text_of(editor) == (rejected ? QStringLiteral("a\nfoo") : QStringLiteral("a\n")));
                SQ_EXPECT(clipboard->text() == (rejected ?
                    QStringLiteral("previous clipboard") : QStringLiteral("source:foo")));
            }
        }
    }
}

void test_line_clipboard_markers_follow_view_policy()
{
    const QString markers[] = {
        QString(),
        QStringLiteral("VisualStudioEditorOperationsLineCutCopyClipboardTag"),
        QStringLiteral("application/x-qt-windows-mime;value=\"VisualStudioEditorOperationsLineCutCopyClipboardTag\""),
    };
#if defined(Q_OS_WIN)
    constexpr bool k_native_line_copy = true;
#else
    constexpr bool k_native_line_copy = false;
#endif

    for (const QString& marker : markers) {
        for (const bool cross_platform : {false, true}) {
            for (const bool selected : {false, true}) {
                for (const bool handled : {false, true}) {
                    Event_editor editor;
                    SQ_EXPECT(!editor.cross_platform_line_copy_enabled());
                    editor.set_cross_platform_line_copy_enabled(cross_platform);
                    SQ_EXPECT(editor.cross_platform_line_copy_enabled() == cross_platform);
                    editor.setProperty("text", QStringLiteral("ab\ncd"));
                    editor.send(SCI_SETEOLMODE, SC_EOL_LF);
                    editor.send(SCI_EMPTYUNDOBUFFER);
                    editor.send(SCI_SETSEL, selected ? 3 : 4, selected ? 5 : 4);

                    auto* mime_data = new QMimeData;
                    mime_data->setText(QStringLiteral("x\n"));
                    if (!marker.isEmpty()) {
                        mime_data->setData(marker, QByteArray());
                    }
                    QGuiApplication::clipboard()->setMimeData(mime_data);

                    int handler_calls = 0;
                    if (handled) {
                        editor.set_edit_handler([
                                &handler_calls, selected
                            ](
                                const ScintillaQuick_edit_transaction& transaction)
                            {
                                ++handler_calls;
                                SQ_EXPECT(transaction.replacements.size() == 1);
                                const auto& replacement = transaction.replacements.front();
                                SQ_EXPECT(replacement.position == (selected ? 3 : 4));
                                SQ_EXPECT(replacement.deleted_length == (selected ? 2 : 0));
                                SQ_EXPECT(replacement.inserted_text == QByteArray("x\n"));
                                return apply_exactly(transaction);
                            });
                    }

                    const bool line_paste =
                        !selected && !marker.isEmpty() && (k_native_line_copy || cross_platform);
                    const bool blocked = handled && line_paste;
                    editor.send(SCI_PASTE);
                    SQ_EXPECT(handler_calls == (handled && !blocked ? 1 : 0));
                    SQ_EXPECT(editor.send(SCI_GETSTATUS) == (blocked ? SC_STATUS_FAILURE : SC_STATUS_OK));
                    const QString expected = blocked
                        ? QStringLiteral("ab\ncd")
                        : selected
                            ? QStringLiteral("ab\nx\n")
                            : line_paste ? QStringLiteral("ab\nx\ncd") : QStringLiteral("ab\ncx\nd");
                    SQ_EXPECT(text_of(editor) == expected);
                    SQ_EXPECT(editor.send(SCI_CANUNDO) == !blocked);
                    if (blocked) {
                        SQ_EXPECT(editor.send(SCI_GETANCHOR) == 4);
                        SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 4);
                    }
                    else {
                        editor.set_edit_handler({});
                        editor.send(SCI_UNDO);
                        SQ_EXPECT(text_of(editor) == QStringLiteral("ab\ncd"));
                    }
                }
            }
        }
    }
}

void test_unsupported_multi_selection_fails_closed()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abcd"));
    editor.send(SCI_SETMULTIPLESELECTION, 1);
    editor.send(SCI_SETSEL, 0, 1);
    editor.send(SCI_ADDSELECTION, 3, 2);

    int calls = 0;
    editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction&) {
            ++calls;
            return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::DECLINED, {}};
        });
    editor.send(SCI_REPLACESEL, 0, reinterpret_cast<Scintilla::sptr_t>("x"));
    SQ_EXPECT(calls == 0);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
}

void test_native_edit_commands_obey_edit_handler_boundary()
{
    // The edit handler owns all document changes, including native commands
    // that cannot be represented by a single replacement transaction.
    for (const unsigned int command : {SCI_LINEINDENT, SCI_LINEDEDENT, SCI_CUTALLOWLINE}) {
        ScintillaQuick_item editor;
        const QString text = QStringLiteral("    first line\n    second line");
        editor.setProperty("text", text);
        editor.send(SCI_SETSEL, 6, 6);
        const auto revision = editor.native_content_revision();
        editor.set_edit_handler(
            [](const ScintillaQuick_edit_transaction&) {
                return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::DECLINED, {}};
            });
        editor.send(command);
        SQ_EXPECT(text_of(editor) == text);
        SQ_EXPECT(editor.native_content_revision() == revision);
        SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
    }
}

void test_anchor_queries_track_selection_anchor()
{
    Event_editor forward_editor;
    forward_editor.setProperty("text", QStringLiteral("abcdefgh"));
    forward_editor.send(SCI_SETSEL, 2, 6); // anchor 2, caret 6
    SQ_EXPECT(forward_editor.query_input_method(Qt::ImCursorPosition).toInt() == 6);
    SQ_EXPECT(forward_editor.query_input_method(Qt::ImAnchorPosition).toInt() == 2);

    Event_editor backward_editor;
    backward_editor.setProperty("text", QStringLiteral("abcdefgh"));
    backward_editor.send(SCI_SETSEL, 6, 2); // anchor 6, caret 2
    SQ_EXPECT(backward_editor.query_input_method(Qt::ImCursorPosition).toInt() == 2);
    SQ_EXPECT(backward_editor.query_input_method(Qt::ImAnchorPosition).toInt() == 6);
}

void test_supplementary_plane_key_text_inserts()
{
    const QString emoji = QString::fromUcs4(U"\U0001F600");

    ScintillaQuick_item native_editor;
    native_editor.setProperty("text", QStringLiteral("a"));
    native_editor.send(SCI_SETSEL, 1, 1);
    QKeyEvent native_event(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, emoji);
    QGuiApplication::sendEvent(&native_editor, &native_event);
    SQ_EXPECT(native_event.isAccepted());
    SQ_EXPECT(text_of(native_editor) == QStringLiteral("a") + emoji);

    ScintillaQuick_item handled_editor;
    handled_editor.setProperty("text", QStringLiteral("a"));
    handled_editor.send(SCI_SETSEL, 1, 1);
    ScintillaQuick_edit_replacement observed;
    handled_editor.set_edit_handler(
        [&](const ScintillaQuick_edit_transaction& transaction) {
            observed = transaction.replacements.front();
            return apply_exactly(transaction);
        });
    QKeyEvent handled_event(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, emoji);
    QGuiApplication::sendEvent(&handled_editor, &handled_event);
    SQ_EXPECT(handled_event.isAccepted());
    SQ_EXPECT(observed.inserted_text == emoji.toUtf8());
    SQ_EXPECT(text_of(handled_editor) == QStringLiteral("a") + emoji);
}

void test_text_changed_notification_coalescing()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abc"));

    int text_changed_count = 0;
    QObject::connect(
        &editor,
        &ScintillaQuick_item::textChanged,
        [&] { ++text_changed_count; });

    // setText produces delete+insert (two SCN_MODIFIED) but must emit once.
    editor.setProperty("text", QStringLiteral("xyz"));
    SQ_EXPECT(text_changed_count == 1);

    // A direct mutation through send() emits once.
    editor.sends(SCI_INSERTTEXT, 3, "!");
    SQ_EXPECT(text_of(editor) == QStringLiteral("xyz!"));
    SQ_EXPECT(text_changed_count == 2);

    // Read-only queries must not emit.
    editor.send(SCI_GETTEXTLENGTH);
    editor.send(SCI_GETCURRENTPOS);
    SQ_EXPECT(text_changed_count == 2);

    // A rejected edit must not emit.
    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::REJECTED,
                {}};
        });
    editor.sends(SCI_INSERTTEXT, 4, "q");
    SQ_EXPECT(text_of(editor) == QStringLiteral("xyz!"));
    SQ_EXPECT(text_changed_count == 2);
}

void test_rejected_settext_skips_post_actions()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abc"));
    editor.sends(SCI_INSERTTEXT, 3, "d");
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));

    int text_changed_count = 0;
    QObject::connect(
        &editor,
        &ScintillaQuick_item::textChanged,
        [&] { ++text_changed_count; });

    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::REJECTED,
                {}};
        });
    editor.setProperty("text", QStringLiteral("xyz"));
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
    SQ_EXPECT(text_changed_count == 0);
    SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);

    // The rejected setText must not have emptied the undo history.
    editor.set_edit_handler({});
    editor.send(SCI_UNDO);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abc"));
}

void test_deferred_settext_preserves_edit_outcomes()
{
    enum class Outcome
    {
        NATIVE,
        DECLINED,
        APPLIED,
        REJECTED,
        READONLY,
        EXTERNALLY_HANDLED,
        NOOP_APPLY,
    };
    const QString replacement = QStringLiteral("new\nbody");
    for (bool deferred : {false, true}) {
        for (Outcome outcome : {Outcome::NATIVE, Outcome::DECLINED, Outcome::APPLIED,
                 Outcome::REJECTED, Outcome::READONLY, Outcome::EXTERNALLY_HANDLED,
                 Outcome::NOOP_APPLY})
        {
            Colourise_counting_editor editor;
            editor.setProperty("text", QStringLiteral("seed"));
            editor.sends(SCI_INSERTTEXT, 4, " change");
            SQ_EXPECT(editor.send(SCI_CANUNDO) != 0);
            editor.setFocus(false);
            editor.reset_colourise_requests();

            int handler_calls = 0;
            if (outcome == Outcome::READONLY) {
                editor.setProperty("readonly", true);
            }
            else
            if (outcome != Outcome::NATIVE) {
                editor.set_edit_handler([&](const ScintillaQuick_edit_transaction& transaction) {
                    ++handler_calls;
                    SQ_EXPECT(transaction.replacements.size() == 1);
                    if (transaction.replacements.size() != 1) {
                        return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::REJECTED, {}};
                    }
                    const auto& edit = transaction.replacements.front();
                    SQ_EXPECT(edit.position == 0 && edit.deleted_length == 11);
                    SQ_EXPECT(edit.inserted_text == replacement.toUtf8());
                    switch (outcome) {
                    case Outcome::APPLIED:
                        return apply_exactly(transaction);
                    case Outcome::REJECTED:
                        return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::REJECTED, {}};
                    case Outcome::EXTERNALLY_HANDLED:
                        return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::HANDLED, {}};
                    case Outcome::NOOP_APPLY:
                        return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::HANDLED,
                            [](ScintillaQuick_item&) {}};
                    default:
                        return ScintillaQuick_edit_result{};
                    }
                });
            }

            int text_changes = 0;
            QString signalled_text;
            bool signalled_undo = true;
            bool signalled_focus = false;
            int signalled_colourises = -1;
            const auto connection = QObject::connect(&editor, &ScintillaQuick_item::textChanged, [&] {
                ++text_changes;
                signalled_text = text_of(editor);
                signalled_undo = editor.send(SCI_CANUNDO) != 0;
                signalled_focus = editor.hasFocus();
                signalled_colourises = editor.full_colourise_requests();
            });

            if (deferred) {
                editor.set_text_deferred_styling(replacement);
            }
            else {
                editor.setProperty("text", replacement);
            }
            const bool changed = outcome == Outcome::NATIVE || outcome == Outcome::DECLINED ||
                outcome == Outcome::APPLIED;
            SQ_EXPECT(text_of(editor) == (changed ? replacement : QStringLiteral("seed change")));
            SQ_EXPECT(handler_calls == (outcome == Outcome::NATIVE || outcome == Outcome::READONLY ? 0 : 1));
            SQ_EXPECT(text_changes == (changed ? 1 : 0));
            SQ_EXPECT(editor.full_colourise_requests() == (changed && !deferred ? 1 : 0));
            SQ_EXPECT(editor.hasFocus() == changed);
            if (outcome == Outcome::REJECTED) {
                SQ_EXPECT(editor.send(SCI_GETSTATUS) == SC_STATUS_FAILURE);
            }
            if (changed) {
                // The shared setter must publish only after successful-mutation
                // post-actions, even when final syntax configuration is deferred.
                SQ_EXPECT(signalled_text == replacement);
                SQ_EXPECT(!signalled_undo && signalled_focus);
                SQ_EXPECT(signalled_colourises == (deferred ? 0 : 1));
                SQ_EXPECT(editor.send(SCI_CANUNDO) == 0);
            }
            else {
                QObject::disconnect(connection);
                editor.set_edit_handler({});
                editor.setProperty("readonly", false);
                // SCI_CANUNDO reports availability, including read-only state.
                // After restoring editability, the original undo must survive.
                SQ_EXPECT(editor.send(SCI_CANUNDO) != 0);
                editor.send(SCI_UNDO);
                SQ_EXPECT(text_of(editor) == QStringLiteral("seed"));
            }
        }
    }
}

void test_deferred_settext_preserves_observer_styling()
{
    Colourise_counting_editor editor;
    editor.setProperty("text", QStringLiteral("seed"));
    editor.reset_colourise_requests();
    QObject::connect(&editor, &ScintillaQuick_item::styleNeeded, [&](Scintilla::Position end) {
        editor.send(SCI_STARTSTYLING, 0);
        editor.send(SCI_SETSTYLING, static_cast<uptr_t>(end), 3);
    });

    int text_changes = 0;
    QObject::connect(&editor, &ScintillaQuick_item::textChanged, [&] {
        if (++text_changes != 1) {
            return;
        }
        SQ_EXPECT(editor.full_colourise_requests() == 0);
        // Deferring this setter's pass must not swallow a receiver's explicit
        // styling request or the automatic pass of a reentrant ordinary setter.
        editor.send(SCI_COLOURISE, 0, -1);
        SQ_EXPECT(editor.full_colourise_requests() == 1);
        SQ_EXPECT(editor.send(SCI_GETENDSTYLED) == editor.send(SCI_GETLENGTH));
        SQ_EXPECT(editor.send(SCI_GETSTYLEAT, 0) == 3);
        editor.setProperty("text", QStringLiteral("observer text"));
    });

    editor.set_text_deferred_styling(QStringLiteral("outer text"));
    SQ_EXPECT(text_changes == 2);
    SQ_EXPECT(text_of(editor) == QStringLiteral("observer text"));
    SQ_EXPECT(editor.full_colourise_requests() == 2);
    SQ_EXPECT(editor.send(SCI_GETENDSTYLED) == editor.send(SCI_GETLENGTH));
    SQ_EXPECT(editor.send(SCI_GETSTYLEAT, 0) == 3);
}

void test_find_replace_edit_boundary_outcomes()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("foo bar foo"));
    editor.setProperty("findText", QStringLiteral("foo"));
    editor.setProperty("replacementText", QStringLiteral("baz"));
    SQ_EXPECT(editor.findNext());

    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::REJECTED,
                {}};
        });
    SQ_EXPECT(!editor.replaceSelection());
    SQ_EXPECT(text_of(editor) == QStringLiteral("foo bar foo"));
    // A rejected replacement must not advance past the current match.
    SQ_EXPECT(!editor.replaceAndFind());
    SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 0);
    SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 3);

    // HANDLED without an apply callback: claimed externally, local document
    // and target state unchanged.
    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::HANDLED,
                {}};
        });
    SQ_EXPECT(editor.replaceSelection());
    SQ_EXPECT(text_of(editor) == QStringLiteral("foo bar foo"));
    SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 0);
    SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 3);

    // HANDLED with an apply callback: local document changes.
    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction& transaction) {
            return apply_exactly(transaction);
        });
    SQ_EXPECT(editor.replaceSelection());
    SQ_EXPECT(text_of(editor) == QStringLiteral("baz bar foo"));

    // replaceAll stops after an externally handled replacement instead of
    // advancing on stale target state.
    ScintillaQuick_item external_editor;
    external_editor.setProperty("text", QStringLiteral("foo foo foo"));
    external_editor.setProperty("findText", QStringLiteral("foo"));
    external_editor.setProperty("replacementText", QStringLiteral("baz"));
    external_editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::HANDLED,
                {}};
        });
    SQ_EXPECT(external_editor.replaceAll() == 1);
    SQ_EXPECT(text_of(external_editor) == QStringLiteral("foo foo foo"));

    // replaceAll stops on rejection.
    ScintillaQuick_item rejected_editor;
    rejected_editor.setProperty("text", QStringLiteral("foo foo foo"));
    rejected_editor.setProperty("findText", QStringLiteral("foo"));
    rejected_editor.setProperty("replacementText", QStringLiteral("baz"));
    rejected_editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::REJECTED,
                {}};
        });
    SQ_EXPECT(rejected_editor.replaceAll() == 0);
    SQ_EXPECT(text_of(rejected_editor) == QStringLiteral("foo foo foo"));

    // Native replaceAll still replaces every match.
    ScintillaQuick_item native_editor;
    native_editor.setProperty("text", QStringLiteral("foo foo foo"));
    native_editor.setProperty("findText", QStringLiteral("foo"));
    native_editor.setProperty("replacementText", QStringLiteral("baz"));
    SQ_EXPECT(native_editor.replaceAll() == 3);
    SQ_EXPECT(text_of(native_editor) == QStringLiteral("baz baz baz"));
}

void test_native_paste_requires_text_clipboard()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("selected text"));
    editor.send(SCI_EMPTYUNDOBUFFER);
    editor.send(SCI_SETSAVEPOINT);
    editor.send(SCI_SETSEL, 8, 0);

    auto* image_mime = new QMimeData;
    QImage image(2, 2, QImage::Format_ARGB32);
    image.fill(Qt::red);
    image_mime->setImageData(image);
    SQ_EXPECT(!image_mime->hasText());
    QGuiApplication::clipboard()->setMimeData(image_mime);

    SQ_EXPECT(editor.send(SCI_CANPASTE) == 0);
    editor.send(SCI_PASTE);
    QKeyEvent paste(QEvent::KeyPress, Qt::Key_V, Qt::ControlModifier);
    QGuiApplication::sendEvent(&editor, &paste);
    SQ_EXPECT(text_of(editor) == QStringLiteral("selected text"));
    SQ_EXPECT(editor.send(SCI_GETANCHOR) == 8);
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 0);
    SQ_EXPECT(editor.send(SCI_CANUNDO) == 0);
    SQ_EXPECT(editor.send(SCI_GETMODIFY) == 0);

    QGuiApplication::clipboard()->setText(QStringLiteral("pasted"));
    SQ_EXPECT(editor.send(SCI_CANPASTE) != 0);
    editor.send(SCI_PASTE);
    SQ_EXPECT(text_of(editor) == QStringLiteral("pasted text"));
    editor.send(SCI_UNDO);
    SQ_EXPECT(text_of(editor) == QStringLiteral("selected text"));
    editor.setProperty("readonly", true);
    SQ_EXPECT(editor.send(SCI_CANPASTE) == 0);
}

void test_paste_supplied_text_preserves_clipboard()
{
    ScintillaQuick_item editor;
    auto* mime = new QMimeData;
    mime->setText(QStringLiteral("original"));
    mime->setHtml(QStringLiteral("<b>original</b>"));
    QGuiApplication::clipboard()->setMimeData(mime);

    editor.setProperty("text", QStringLiteral("AoldB"));
    editor.send(SCI_SETEOLMODE, SC_EOL_CRLF);
    editor.send(SCI_SETSEL, 4, 1);
    editor.paste_text({});
    SQ_EXPECT(editor.send(SCI_GETANCHOR) == 4);
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 1);
    SQ_EXPECT(!editor.send(SCI_CANUNDO));

    const QString supplied = QStringLiteral("caf\u00e9\n\u03a9");
    int changes = 0;
    QObject::connect(&editor, &ScintillaQuick_item::textChanged, [&] { ++changes; });
    editor.paste_text(supplied);
    SQ_EXPECT(text_of(editor) == QStringLiteral("Acaf\u00e9\r\n\u03a9B"));
    SQ_EXPECT(changes == 1);
    editor.send(SCI_UNDO);
    SQ_EXPECT(text_of(editor) == QStringLiteral("AoldB"));
    editor.send(SCI_SETSEL, 4, 1);
    editor.setProperty("readonly", true);
    editor.paste_text(supplied);
    SQ_EXPECT(text_of(editor) == QStringLiteral("AoldB"));
    SQ_EXPECT(editor.send(SCI_GETANCHOR) == 4);
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 1);
    editor.setProperty("readonly", false);
    bool intercepted = false;
    editor.set_edit_handler([&](const ScintillaQuick_edit_transaction& transaction) {
        intercepted = true;
        SQ_EXPECT(transaction.replacements.size() == 1);
        const auto& replacement = transaction.replacements.front();
        SQ_EXPECT(replacement.position == 1 && replacement.deleted_length == 3);
        SQ_EXPECT(replacement.inserted_text == QStringLiteral("caf\u00e9\r\n\u03a9").toUtf8());
        return ScintillaQuick_edit_result{ScintillaQuick_edit_disposition::REJECTED, {}};
    });
    editor.paste_text(supplied);
    SQ_EXPECT(intercepted);
    SQ_EXPECT(text_of(editor) == QStringLiteral("AoldB"));
    editor.set_edit_handler({});
    editor.setProperty("text", QStringLiteral("a\n123456789\n"));
    editor.send(SCI_LINEEND);
    editor.paste_text(QStringLiteral("bcde"));
    editor.send(SCI_LINEDOWN);
    SQ_EXPECT(editor.send(SCI_GETCURRENTPOS) == 11);
    SQ_EXPECT(QGuiApplication::clipboard()->text() == QStringLiteral("original"));
    SQ_EXPECT(QGuiApplication::clipboard()->mimeData()->html() == QStringLiteral("<b>original</b>"));
}

void test_regex_selection_keeps_document_context()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("CD"));
    editor.setFindOptions(SCFIND_MATCHCASE | SCFIND_REGEXP | SCFIND_CXX11REGEX);
    editor.setFindText(QStringLiteral("(C)(?=D)"));
    editor.setReplacementText(QStringLiteral("\\1X"));
    SQ_EXPECT(editor.findNext());
    SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 0);
    SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 1);
    SQ_EXPECT(editor.replaceSelection());
    SQ_EXPECT(text_of(editor) == QStringLiteral("CXD"));

    editor.setProperty("text", QStringLiteral("CD"));
    editor.setFindText(QStringLiteral("C(?!D)"));
    editor.setReplacementText(QStringLiteral("X"));
    editor.send(SCI_SETSEL, 0, 1);
    SQ_EXPECT(!editor.replaceSelection());
    SQ_EXPECT(text_of(editor) == QStringLiteral("CD"));

    editor.setFindText(QStringLiteral("C$"));
    editor.send(SCI_SETSEL, 0, 1);
    SQ_EXPECT(!editor.replaceSelection());
    SQ_EXPECT(text_of(editor) == QStringLiteral("CD"));

    editor.setFindText(QStringLiteral("C.*"));
    editor.send(SCI_SETSEL, 0, 1);
    SQ_EXPECT(!editor.replaceSelection());
    SQ_EXPECT(text_of(editor) == QStringLiteral("CD"));
}

void test_readonly_notification_covers_direct_messages()
{
    ScintillaQuick_item editor;

    int readonly_changed_count = 0;
    QObject::connect(
        &editor,
        &ScintillaQuick_item::readonlyChanged,
        [&] { ++readonly_changed_count; });

    // A direct message bypassing the property setter must still notify.
    editor.send(SCI_SETREADONLY, 1);
    SQ_EXPECT(readonly_changed_count == 1);
    SQ_EXPECT(editor.property("readonly").toBool());

    // Re-applying the same value must not notify.
    editor.send(SCI_SETREADONLY, 1);
    SQ_EXPECT(readonly_changed_count == 1);

    // The property setter notifies exactly once.
    editor.setProperty("readonly", false);
    SQ_EXPECT(readonly_changed_count == 2);
    SQ_EXPECT(!editor.property("readonly").toBool());
}

void test_transaction_tracking_survives_unhandled_nested_undo_groups()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("a"));

    std::vector<std::uint64_t> transaction_ids;
    ScintillaQuick_edit_handler handler =
        [&](const ScintillaQuick_edit_transaction& transaction) {
            transaction_ids.push_back(transaction.transaction_id);
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::DECLINED,
                {}};
        };

    editor.set_edit_handler(handler);
    editor.send(SCI_BEGINUNDOACTION);
    editor.sends(SCI_INSERTTEXT, 1, "b");

    // An untracked nested group while the handler is temporarily absent must
    // not make the still-open outer group lose its transaction identity.
    editor.set_edit_handler({});
    editor.send(SCI_BEGINUNDOACTION);
    editor.send(SCI_ENDUNDOACTION);

    editor.set_edit_handler(handler);
    editor.sends(SCI_INSERTTEXT, 2, "c");
    editor.send(SCI_ENDUNDOACTION);

    SQ_EXPECT(text_of(editor) == QStringLiteral("abc"));
    SQ_EXPECT(transaction_ids.size() == 2);
    if (transaction_ids.size() == 2) {
        SQ_EXPECT(transaction_ids[0] == transaction_ids[1]);
    }
}

void test_native_readonly_settext_preserves_undo()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abc"));
    editor.sends(SCI_INSERTTEXT, 3, "d");
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));
    SQ_EXPECT(editor.send(SCI_CANUNDO) != 0);

    editor.setProperty("readonly", true);
    editor.setProperty("text", QStringLiteral("xyz"));
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));

    editor.setProperty("readonly", false);
    SQ_EXPECT(editor.send(SCI_CANUNDO) != 0);
    editor.send(SCI_UNDO);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abc"));
}

void test_noop_apply_is_not_reported_as_local_change()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abc"));
    editor.sends(SCI_INSERTTEXT, 3, "d");
    SQ_EXPECT(editor.send(SCI_CANUNDO) != 0);

    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::HANDLED,
                [](ScintillaQuick_item&) {
                    // Deliberately does not mutate the local document.
                }};
        });
    editor.setProperty("text", QStringLiteral("xyz"));
    SQ_EXPECT(text_of(editor) == QStringLiteral("abcd"));

    editor.set_edit_handler({});
    SQ_EXPECT(editor.send(SCI_CANUNDO) != 0);
    editor.send(SCI_UNDO);
    SQ_EXPECT(text_of(editor) == QStringLiteral("abc"));
}

void test_text_changed_is_emitted_after_settext_post_actions()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("abc"));

    bool signal_seen = false;
    bool can_undo_when_signalled = true;
    QObject::connect(
        &editor,
        &ScintillaQuick_item::textChanged,
        [&] {
            signal_seen = true;
            can_undo_when_signalled = editor.send(SCI_CANUNDO) != 0;
        });

    editor.setProperty("text", QStringLiteral("xyz"));
    SQ_EXPECT(signal_seen);
    SQ_EXPECT(!can_undo_when_signalled);
}

void test_text_changed_uses_actual_mutations_not_public_notifications()
{
    ScintillaQuick_item masked_editor;
    masked_editor.setProperty("text", QStringLiteral("a"));
    int masked_count = 0;
    QObject::connect(
        &masked_editor,
        &ScintillaQuick_item::textChanged,
        [&] { ++masked_count; });

    masked_editor.send(SCI_SETMODEVENTMASK, 0);
    masked_editor.sends(SCI_INSERTTEXT, 1, "b");
    SQ_EXPECT(text_of(masked_editor) == QStringLiteral("ab"));
    SQ_EXPECT(masked_count == 1);

    ScintillaQuick_item forged_editor;
    forged_editor.setProperty("text", QStringLiteral("a"));
    int forged_count = 0;
    QObject::connect(
        &forged_editor,
        &ScintillaQuick_item::textChanged,
        [&] { ++forged_count; });

    Scintilla::NotificationData forged = {};
    forged.nmhdr.code = Scintilla::Notification::Modified;
    forged.modificationType = Scintilla::ModificationFlags::InsertText;
    forged_editor.notifyParent(forged);
    SQ_EXPECT(text_of(forged_editor) == QStringLiteral("a"));
    SQ_EXPECT(forged_count == 0);
}

void test_text_changed_is_scoped_to_logical_operations()
{
    ScintillaQuick_item key_editor;
    key_editor.setProperty("text", QStringLiteral("abc"));
    key_editor.send(SCI_SETSEL, 1, 2);
    int key_change_count = 0;
    QObject::connect(
        &key_editor,
        &ScintillaQuick_item::textChanged,
        [&] { ++key_change_count; });

    QKeyEvent key_event(
        QEvent::KeyPress,
        Qt::Key_X,
        Qt::NoModifier,
        QStringLiteral("x"));
    QGuiApplication::sendEvent(&key_editor, &key_event);
    SQ_EXPECT(key_event.isAccepted());
    SQ_EXPECT(text_of(key_editor) == QStringLiteral("axc"));
    SQ_EXPECT(key_change_count == 1);

    ScintillaQuick_item replace_all_editor;
    replace_all_editor.setProperty("text", QStringLiteral("foo foo foo"));
    replace_all_editor.setProperty("findText", QStringLiteral("foo"));
    replace_all_editor.setProperty("replacementText", QStringLiteral("bar"));
    int replace_all_change_count = 0;
    QObject::connect(
        &replace_all_editor,
        &ScintillaQuick_item::textChanged,
        [&] { ++replace_all_change_count; });

    SQ_EXPECT(replace_all_editor.replaceAll() == 3);
    SQ_EXPECT(text_of(replace_all_editor) == QStringLiteral("bar bar bar"));
    SQ_EXPECT(replace_all_change_count == 1);
}

void test_external_replace_and_find_does_not_use_stale_target()
{
    ScintillaQuick_item editor;
    editor.setProperty("text", QStringLiteral("foo foo"));
    editor.setProperty("findText", QStringLiteral("foo"));
    editor.setProperty("replacementText", QStringLiteral("bar"));
    SQ_EXPECT(editor.findNext());
    SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 0);
    SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 3);

    editor.set_edit_handler(
        [](const ScintillaQuick_edit_transaction&) {
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::HANDLED,
                {}};
        });
    SQ_EXPECT(editor.replaceAndFind());
    SQ_EXPECT(text_of(editor) == QStringLiteral("foo foo"));
    SQ_EXPECT(editor.send(SCI_GETSELECTIONSTART) == 0);
    SQ_EXPECT(editor.send(SCI_GETSELECTIONEND) == 3);
}

void test_handled_target_replacement_restores_target()
{
    // SCI_REPLACETARGET defines the target as the inserted text even when
    // the owning model applies its edit through other Scintilla messages.
    for (const QByteArray replacement : {QByteArray("f"), QByteArray("bar\nfoo")}) {
        ScintillaQuick_item editor;
        editor.setProperty("text", QStringLiteral("foo foo"));
        editor.setProperty("findText", QStringLiteral("foo"));
        editor.setProperty("replacementText", QString::fromUtf8(replacement));
        int calls = 0;
        const auto handler = [&](const ScintillaQuick_edit_transaction& transaction) {
            ++calls;
            // Bound a broken Replace All loop so the regression fails
            // instead of exhausting memory on repeated inserted matches.
            if (calls > 2) {
                return ScintillaQuick_edit_result{
                    ScintillaQuick_edit_disposition::REJECTED, {}};
            }
            const auto edit = transaction.replacements.front();
            return ScintillaQuick_edit_result{
                ScintillaQuick_edit_disposition::HANDLED,
                [edit](ScintillaQuick_item& target) {
                    target.send(SCI_DELETERANGE, edit.position, edit.deleted_length);
                    target.sends(SCI_INSERTTEXT, edit.position, edit.inserted_text.constData());
                }};
        };
        editor.set_edit_handler(handler);
        editor.send(SCI_SETTARGETRANGE, 0, 3);
        editor.sends(SCI_REPLACETARGET, replacement.size(), replacement.constData());
        SQ_EXPECT(editor.send(SCI_GETTARGETSTART) == 0);
        SQ_EXPECT(editor.send(SCI_GETTARGETEND) == replacement.size());
        editor.set_edit_handler({});
        editor.setProperty("text", QStringLiteral("foo foo"));
        calls = 0;
        editor.set_edit_handler(handler);
        SQ_EXPECT(editor.replaceAll() == 2);
        SQ_EXPECT(calls == 2);
        SQ_EXPECT(text_of(editor).toUtf8() == replacement + " " + replacement);
    }
}

void test_input_method_offsets_use_utf16_units()
{
    Event_editor editor;
    const QString text = QString::fromUcs4(U"\u00E9\U0001F600x");
    editor.setProperty("text", text);

    // UTF-8 byte position 6 is UTF-16 position 3 (é = 1 unit, emoji = 2).
    editor.send(SCI_SETSEL, 6, 6);
    SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition).toInt() == 3);
    SQ_EXPECT(editor.query_input_method(Qt::ImAnchorPosition).toInt() == 3);

    editor.send(SCI_SETSEL, 6, 0); // anchor after the emoji, caret at start
    SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition).toInt() == 0);
    SQ_EXPECT(editor.query_input_method(Qt::ImAnchorPosition).toInt() == 3);
}

void test_input_method_geometry_after_composition()
{
    for (const bool commit : {false, true}) {
        Event_editor editor;
        editor.setWidth(640);
        editor.setHeight(240);
        editor.send(SCI_SETMARGINWIDTHN, 0, 60);
        editor.setProperty("text", QStringLiteral("initial text"));
        editor.send(SCI_SETSEL, 2, 2);
        QInputMethodEvent preedit(QStringLiteral("candidate"), {});
        editor.deliver_input_method(&preedit);
        QInputMethodEvent finish;
        if (commit) {
            finish.setCommitString(QStringLiteral("done"));
        }
        editor.deliver_input_method(&finish);
        editor.send(SCI_SETSEL, 1, 1);
        const QRectF cursor = editor.query_input_method(Qt::ImCursorRectangle).toRectF();
        const QRectF anchor = editor.query_input_method(Qt::ImAnchorRectangle).toRectF();
        SQ_EXPECT(cursor.topLeft() == anchor.topLeft());
        SQ_EXPECT(editor.query_input_method(Qt::ImCursorRectangle, {}).toRectF() == cursor);
        SQ_EXPECT(editor.query_input_method(Qt::ImAnchorRectangle, {}).toRectF() == anchor);
        SQ_EXPECT(editor.query_input_method(Qt::ImCursorPosition, anchor.center()).toInt() == 1);
    }
}

void test_horizontal_scroll_survives_edit_and_margin_update()
{
    Event_editor editor;
    editor.setWidth(640);
    editor.setHeight(240);
    editor.setProperty("text", QString(400, QLatin1Char('x')));
    editor.capture();
    editor.send(SCI_SETSEL, 100, 100);
    const int caret_x = static_cast<int>(editor.send(SCI_POINTXFROMPOSITION, 0, 100));
    const int offset = caret_x + static_cast<int>(editor.send(SCI_GETXOFFSET)) - 250;
    SQ_EXPECT(offset > 0);
    editor.send(SCI_SETXOFFSET, offset);
    SQ_EXPECT(editor.send(SCI_POINTXFROMPOSITION, 0, 100) == 250);
    editor.send(SCI_DELETEBACK);
    SQ_EXPECT(editor.send(SCI_GETXOFFSET) == offset);
    editor.capture();
    SQ_EXPECT(editor.send(SCI_GETXOFFSET) == offset);
    const auto margin_width = editor.send(SCI_GETMARGINWIDTHN, 0);
    editor.send(SCI_SETMARGINWIDTHN, 0, margin_width);
    SQ_EXPECT(editor.send(SCI_GETXOFFSET) == offset);
    editor.capture();
    SQ_EXPECT(editor.send(SCI_GETXOFFSET) == offset);
}

void test_horizontal_scroll_range_tracks_viewport()
{
    Event_editor editor;
    editor.setSize(QSizeF(1200, 240));
    editor.setProperty("text", QStringLiteral("A short line with room to spare."));
    editor.capture();
    SQ_EXPECT(editor.horizontal_scroll_max() == 0);
    const int original_page = editor.horizontal_scroll_page();
    editor.setWidth(editor.width() - 96);
    editor.capture();
    SQ_EXPECT(editor.horizontal_scroll_page() == original_page - 96);
    SQ_EXPECT(editor.horizontal_scroll_max() == 0);
    SQ_EXPECT(editor.send(SCI_GETXOFFSET) == 0);

    editor.setWidth(320);
    editor.setProperty("text", QString(400, QLatin1Char('x')) +
        QStringLiteral("\nshort").repeated(100));
    editor.capture();
    const int long_width = editor.send(SCI_GETSCROLLWIDTH);
    SQ_EXPECT(editor.horizontal_scroll_max() > 0);
    editor.scrollHorizontal(editor.horizontal_scroll_max() / 2);
    editor.capture();
    SQ_EXPECT(editor.send(SCI_GETXOFFSET) > 0);
    editor.scrollVertical(50);
    editor.capture();
    editor.setWidth(416);
    editor.capture();
    SQ_EXPECT(editor.send(SCI_GETSCROLLWIDTH) == long_width);
    SQ_EXPECT(editor.horizontal_scroll_max() > 0);
    editor.setHeight(320);
    editor.capture();
    SQ_EXPECT(editor.send(SCI_GETSCROLLWIDTH) == long_width);

    editor.scrollVertical(0);
    editor.send(SCI_SETWRAPMODE, SC_WRAP_WORD);
    editor.capture();
    SQ_EXPECT(editor.horizontal_scroll_max() == 0);
    SQ_EXPECT(editor.horizontal_scroll_value() == 0);
    editor.send(SCI_SETWRAPMODE, SC_WRAP_NONE);
    editor.capture();
    SQ_EXPECT(editor.horizontal_scroll_max() > 0);

    editor.setWidth(long_width + 200);
    editor.capture();
    SQ_EXPECT(editor.horizontal_scroll_max() == 0);
    SQ_EXPECT(editor.send(SCI_GETXOFFSET) == 0);
}

void test_ui_and_capture_notifications()
{
    Event_editor editor;
    editor.setWidth(640);
    editor.setHeight(240);
    editor.setProperty("text", QStringLiteral("sample"));
    QGuiApplication::processEvents(QEventLoop::AllEvents);
    int selection_updates = 0;
    int completed_captures = 0;
    QObject::connect(&editor, &ScintillaQuick_item::updateUi, [&](Scintilla::Update updated) {
        if ((static_cast<int>(updated) & SC_UPDATE_SELECTION) != 0) {
            ++selection_updates;
        }
    });
    QObject::connect(&editor, &ScintillaQuick_item::painted, [&] { ++completed_captures; });
    editor.send(SCI_SETSEL, 1, 1);
    QGuiApplication::processEvents(QEventLoop::AllEvents);
    SQ_EXPECT(selection_updates > 0);
    selection_updates = 0;
    QKeyEvent select_right(QEvent::KeyPress, Qt::Key_Right, Qt::ShiftModifier);
    QGuiApplication::sendEvent(&editor, &select_right);
    QGuiApplication::processEvents(QEventLoop::AllEvents);
    SQ_EXPECT(selection_updates > 0);
    editor.capture();
    SQ_EXPECT(completed_captures > 0);

    bool reentered = false;
    QObject::connect(&editor, &ScintillaQuick_item::updateUi, [&](Scintilla::Update updated) {
        if (!reentered && (static_cast<int>(updated) & SC_UPDATE_SELECTION) != 0) {
            reentered = true;
            editor.send(SCI_SETSEL, 4, 4);
        }
    });
    selection_updates = 0;
    editor.send(SCI_SETSEL, 3, 3);
    QGuiApplication::processEvents(QEventLoop::AllEvents);
    QGuiApplication::processEvents(QEventLoop::AllEvents);
    SQ_EXPECT(reentered);
    SQ_EXPECT(selection_updates == 2);
}

void test_hidden_property_sync_and_observer_edits()
{
    Event_editor editor;
    editor.setWidth(640);
    editor.setHeight(240);
    editor.setProperty("text", QStringLiteral("one"));
    QGuiApplication::processEvents(QEventLoop::AllEvents);
    int line_changes = 0;
    QObject::connect(&editor, &ScintillaQuick_item::totalLinesChanged, [&] {
        ++line_changes;
        if (line_changes == 1) {
            editor.sends(SCI_APPENDTEXT, 6, "\nthree");
            QGuiApplication::processEvents(QEventLoop::AllEvents);
        }
    });
    editor.sends(SCI_APPENDTEXT, 4, "\ntwo");
    SQ_EXPECT(editor.property("totalLines").toInt() == 2);
    SQ_EXPECT(editor.property("logicalHeight").toInt() ==
        2 * editor.property("charHeight").toInt());
    QGuiApplication::processEvents(QEventLoop::AllEvents);
    QGuiApplication::processEvents(QEventLoop::AllEvents);
    SQ_EXPECT(line_changes == 2);
    SQ_EXPECT(editor.property("totalLines").toInt() == 3);
    SQ_EXPECT(text_of(editor) == QStringLiteral("one\ntwo\nthree"));
    editor.send(SCI_SETSCROLLWIDTH, 1200);
    SQ_EXPECT(editor.property("logicalWidth").toInt() == 1200);
}

void test_current_selection_preserves_embedded_nul()
{
    Event_editor editor;
    const char bytes[] = {'a', '\0', 'b'};
    editor.send(
        SCI_ADDTEXT,
        3,
        reinterpret_cast<Scintilla::sptr_t>(bytes));
    editor.send(SCI_SETSEL, 0, 3);

    const QString selected = editor.query_input_method(Qt::ImCurrentSelection).toString();
    const QString expected = QString::fromLatin1(bytes, 3);
    SQ_EXPECT(selected.size() == 3);
    SQ_EXPECT(selected == expected);
}

void test_document_pointer_updates_text_and_readonly_properties()
{
    ScintillaQuick_item source;
    source.setProperty("text", QStringLiteral("shared"));
    source.setProperty("readonly", true);

    ScintillaQuick_item target;
    target.setProperty("text", QStringLiteral("private"));
    int text_changed_count = 0;
    int readonly_changed_count = 0;
    QObject::connect(
        &target,
        &ScintillaQuick_item::textChanged,
        [&] { ++text_changed_count; });
    QObject::connect(
        &target,
        &ScintillaQuick_item::readonlyChanged,
        [&] { ++readonly_changed_count; });

    const Scintilla::sptr_t document = source.send(SCI_GETDOCPOINTER);
    target.send(SCI_SETDOCPOINTER, 0, document);
    SQ_EXPECT(text_of(target) == QStringLiteral("shared"));
    SQ_EXPECT(target.property("readonly").toBool());
    SQ_EXPECT(text_changed_count == 1);
    SQ_EXPECT(readonly_changed_count == 1);
}

void test_readonly_drop_preserves_modify_attempt_notification()
{
    Event_editor editor;
    editor.setProperty("text", QStringLiteral("a"));
    editor.setProperty("readonly", true);

    int modify_attempt_count = 0;
    QObject::connect(
        &editor,
        &ScintillaQuick_item::modifyAttemptReadOnly,
        [&] { ++modify_attempt_count; });

    QMimeData mime_data;
    mime_data.setText(QStringLiteral("b"));
    QDropEvent drop(
        QPointF(0.0, 0.0),
        Qt::CopyAction,
        &mime_data,
        Qt::LeftButton,
        Qt::NoModifier);
    editor.deliver_drop(&drop);

    SQ_EXPECT(!drop.isAccepted());
    SQ_EXPECT(text_of(editor) == QStringLiteral("a"));
    SQ_EXPECT(modify_attempt_count == 1);
}

void test_native_bookmark_revisions(int notification_mask)
{
    {
        ScintillaQuick_item editor;
        editor.setProperty("text", QStringLiteral("one line"));
        editor.send(SCI_SETMODEVENTMASK, notification_mask);
        editor.send(SCI_MARKERADD, 0, 0);
        const auto lines = editor.native_line_revision();
        bool observed = false;
        QObject::connect(&editor, &ScintillaQuick_item::textChanged, [&] {
            observed = true;
            SQ_EXPECT(editor.send(SCI_GETLENGTH) == 0);
            SQ_EXPECT(editor.send(SCI_GETLINECOUNT) == 1);
            SQ_EXPECT((editor.send(SCI_MARKERGET, 0) & 1) == 0);
            SQ_EXPECT(editor.native_line_revision() != lines);
        });
        editor.send(SCI_DELETERANGE, 0, editor.send(SCI_GETLENGTH));
        SQ_EXPECT(observed);
    }
    {
        ScintillaQuick_item editor;
        editor.setProperty("text", QStringLiteral("old\nbody\nend"));
        editor.send(SCI_SETMODEVENTMASK, notification_mask);
        editor.send(SCI_MARKERADD, 1, 0);
        const auto lines = editor.native_line_revision();
        const auto count = editor.send(SCI_GETLINECOUNT);
        bool observed = false;
        QObject::connect(&editor, &ScintillaQuick_item::textChanged, [&] {
            observed = true;
            SQ_EXPECT(text_of(editor) == QStringLiteral("new\nline\nfin"));
            SQ_EXPECT(editor.send(SCI_GETLINECOUNT) == count);
            SQ_EXPECT(editor.native_line_revision() != lines);
            SQ_EXPECT(editor.send(SCI_MARKERNEXT, 0, 1) == -1);
        });
        editor.send(SCI_SETTARGETRANGE, 0, editor.send(SCI_GETLENGTH));
        editor.sends(SCI_REPLACETARGET, 12, "new\nline\nfin");
        SQ_EXPECT(observed);
    }
    {
        ScintillaQuick_item editor;
        editor.setProperty("text", QStringLiteral("abc"));
        editor.send(SCI_SETMODEVENTMASK, notification_mask);
        editor.send(SCI_MARKERADD, 0, 0);
        const auto lines = editor.native_line_revision();
        const auto markers = editor.native_marker_revision();
        bool observed = false;
        QObject::connect(&editor, &ScintillaQuick_item::textChanged, [&] {
            observed = true;
            SQ_EXPECT(text_of(editor) == QStringLiteral("aQbc"));
            SQ_EXPECT((editor.send(SCI_MARKERGET, 0) & 1) != 0);
            SQ_EXPECT(editor.native_line_revision() == lines);
            SQ_EXPECT(editor.native_marker_revision() == markers);
        });
        editor.sends(SCI_INSERTTEXT, 1, "Q");
        SQ_EXPECT(observed);

        editor.send(SCI_SETFOLDLEVEL, 0, SC_FOLDLEVELBASE | SC_FOLDLEVELHEADERFLAG);
        SQ_EXPECT(editor.native_marker_revision() == markers);
        SQ_EXPECT((editor.send(SCI_MARKERGET, 0) & 1) != 0);
        editor.send(SCI_MARKERDELETE, 0, 0);
        SQ_EXPECT(editor.native_marker_revision() != markers);
        SQ_EXPECT((editor.send(SCI_MARKERGET, 0) & 1) == 0);
        SQ_EXPECT(editor.native_line_revision() == lines);
    }
}

void test_minimal_replace_shared_view_coordinates()
{
    Event_editor first;
    Event_editor second;
    QByteArray original;
    for (int line = 0; line < 100; ++line) {
        original += QByteArray("line ") + QByteArray::number(line) + " middle();\n";
    }
    first.setProperty("text", QString::fromUtf8(original));
    second.send(SCI_SETDOCPOINTER, 0, first.send(SCI_GETDOCPOINTER));
    for (auto* editor : {&first, &second}) {
        editor->setSize(QSizeF(640, 160));
        editor->send(SCI_SETWRAPMODE, SC_WRAP_NONE);
        editor->capture();
    }
    const auto suffix_caret = second.send(SCI_POSITIONFROMLINE, 80) + 2;
    first.send(SCI_SETSEL, 5, 5);
    second.send(SCI_SETSEL, suffix_caret, suffix_caret);
    first.send(SCI_SETFIRSTVISIBLELINE, 10);
    second.send(SCI_SETFIRSTVISIBLELINE, 60);
    const auto first_top = first.send(SCI_GETFIRSTVISIBLELINE);
    const auto second_top = second.send(SCI_GETFIRSTVISIBLELINE);
    SQ_EXPECT(first_top == 10);
    SQ_EXPECT(second_top == 60);
    first.send(SCI_EMPTYUNDOBUFFER);

    QByteArray replacement = original;
    const auto changed_at = first.send(SCI_POSITIONFROMLINE, 50) + 8;
    replacement.insert(changed_at, "expanded_");
    const auto delta = replacement.size() - original.size();
    first.send(SCI_SETTARGETRANGE, 0, original.size());
    first.send(SCI_REPLACETARGETMINIMAL, replacement.size(),
        reinterpret_cast<Scintilla::sptr_t>(replacement.constData()));

    SQ_EXPECT(text_of(first).toUtf8() == replacement);
    SQ_EXPECT(text_of(second).toUtf8() == replacement);
    SQ_EXPECT(first.send(SCI_GETCURRENTPOS) == 5);
    SQ_EXPECT(second.send(SCI_GETCURRENTPOS) == suffix_caret + delta);
    SQ_EXPECT(first.send(SCI_GETFIRSTVISIBLELINE) == first_top);
    SQ_EXPECT(second.send(SCI_GETFIRSTVISIBLELINE) == second_top);
    SQ_EXPECT(first.send(SCI_CANUNDO));
    first.send(SCI_UNDO);
    SQ_EXPECT(text_of(first).toUtf8() == original);
    SQ_EXPECT(text_of(second).toUtf8() == original);
    SQ_EXPECT(first.send(SCI_CANREDO));
    first.send(SCI_REDO);
    SQ_EXPECT(text_of(first).toUtf8() == replacement);
    SQ_EXPECT(text_of(second).toUtf8() == replacement);
}

void test_minimal_replace_utf8_boundaries()
{
    const auto document_bytes = [](ScintillaQuick_item& editor) {
        QByteArray bytes(editor.send(SCI_GETLENGTH) + 1, Qt::Uninitialized);
        editor.send(SCI_GETTEXT, bytes.size(), reinterpret_cast<Scintilla::sptr_t>(bytes.data()));
        bytes.chop(1);
        return bytes;
    };
    const struct
    {
        const char* original;
        const char* replacement;
    } cases[] = {
        {"c3a9",     "c3a8"},
        {"c3a9",     "c2a9"},
        {"e282ac",   "e282ad"},
        {"e18480",   "e28480"},
        {"f09f9881", "f09f9a81"},
        {"c2a9",     "e282a9"},
    };
    const QByteArray prefix("prefix\n");
    const QByteArray suffix("\nsuffix\n");
    for (const auto& test : cases) {
        const QByteArray original    = prefix + QByteArray::fromHex(test.original) + suffix;
        const QByteArray replacement = prefix + QByteArray::fromHex(test.replacement) + suffix;
        for (const int history : {0, SCI_UNDO, SCI_REDO}) {
            ScintillaQuick_item first;
            ScintillaQuick_item second;
            first.setProperty("text", QString::fromUtf8(original));
            second.send(SCI_SETDOCPOINTER, 0, first.send(SCI_GETDOCPOINTER));
            const auto changed_end = original.size() - suffix.size();
            first.send(SCI_SETSEL, changed_end, changed_end);
            second.send(SCI_SETSEL, changed_end + 1, changed_end + 7);
            const auto prefix_marker = first.send(SCI_MARKERADD, 0, 0);
            const auto suffix_marker = first.send(SCI_MARKERADD, 2, 0);
            first.send(SCI_EMPTYUNDOBUFFER);
            first.send(SCI_SETTARGETRANGE, 0, original.size());
            first.send(SCI_REPLACETARGETMINIMAL, replacement.size(),
                reinterpret_cast<Scintilla::sptr_t>(replacement.constData()));

            SQ_EXPECT(document_bytes(first) == replacement);
            SQ_EXPECT(document_bytes(second) == replacement);
            SQ_EXPECT(first.send(SCI_GETTARGETSTART) == prefix.size());
            SQ_EXPECT(first.send(SCI_GETTARGETEND) == replacement.size() - suffix.size());
            SQ_EXPECT(second.send(SCI_GETSELECTIONSTART) == replacement.size() - suffix.size() + 1);
            SQ_EXPECT(second.send(SCI_GETSELECTIONEND) == replacement.size() - suffix.size() + 7);
            SQ_EXPECT(first.send(SCI_MARKERLINEFROMHANDLE, prefix_marker) == 0);
            SQ_EXPECT(first.send(SCI_MARKERLINEFROMHANDLE, suffix_marker) == 2);
            SQ_EXPECT(first.send(SCI_CANUNDO));
            if (history != 0) {
                first.send(SCI_UNDO);
                SQ_EXPECT(document_bytes(first) == original);
                SQ_EXPECT(!first.send(SCI_CANUNDO));
                SQ_EXPECT(first.send(SCI_CANREDO));
            }
            if (history == SCI_REDO) {
                first.send(SCI_REDO);
                SQ_EXPECT(document_bytes(first) == replacement);
            }

            for (auto* editor : {&first, &second}) {
                const QByteArray bytes = document_bytes(*editor);
                for (const int message : {SCI_GETCURRENTPOS, SCI_GETANCHOR}) {
                    const auto position = editor->send(message);
                    SQ_EXPECT(bytes.first(position).isValidUtf8());
                    SQ_EXPECT(bytes.sliced(position).isValidUtf8());
                }
            }
            QKeyEvent key(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
            QCoreApplication::sendEvent(&first, &key);
            SQ_EXPECT(document_bytes(first).isValidUtf8());
            SQ_EXPECT(document_bytes(first) == document_bytes(second));
        }
    }

    for (const int code_page : {SC_CP_UTF8, 0}) {
        ScintillaQuick_item editor;
        const QByteArray original    = QByteArray::fromHex("c3a90a");
        const QByteArray replacement = QByteArray::fromHex("c3a80a");
        editor.send(SCI_SETCODEPAGE, code_page);
        editor.sends(SCI_SETTEXT, 0, original.constData());
        editor.send(SCI_EMPTYUNDOBUFFER);
        const auto revision = editor.native_content_revision();
        editor.send(SCI_SETTARGETRANGE, 1, 2);
        editor.sends(SCI_REPLACETARGETMINIMAL, 1, original.constData() + 1);
        SQ_EXPECT(document_bytes(editor) == original);
        SQ_EXPECT(editor.native_content_revision() == revision);
        SQ_EXPECT(!editor.send(SCI_CANUNDO));
        editor.send(SCI_SETTARGETRANGE, 1, 2);
        editor.sends(SCI_REPLACETARGETMINIMAL, 1, replacement.constData() + 1);
        SQ_EXPECT(document_bytes(editor) == replacement);
        SQ_EXPECT(editor.send(SCI_GETTARGETSTART) == 1);
        SQ_EXPECT(editor.send(SCI_GETTARGETEND) == 2);
    }
}

void test_minimal_replace_preserves_utf8_suffix()
{
    const struct
    {
        const char* original;
        const char* replacement;
        int inserted_length;
    } cases[] = {
        {"e38182e38184", "e38184",       0},
        {"e38182",       "e3818ce38182", 3},
    };
    for (const auto& test : cases) {
        ScintillaQuick_item owner;
        ScintillaQuick_item view;
        const QByteArray original    = QByteArray::fromHex(test.original);
        const QByteArray replacement = QByteArray::fromHex(test.replacement);
        owner.setProperty("text", QString::fromUtf8(original));
        view.send(SCI_SETDOCPOINTER, 0, owner.send(SCI_GETDOCPOINTER));
        view.send(SCI_SETSEL, original.size(), original.size());
        owner.send(SCI_SETTARGETRANGE, 0, original.size());
        owner.send(SCI_REPLACETARGETMINIMAL, replacement.size(),
            reinterpret_cast<Scintilla::sptr_t>(replacement.constData()));

        const auto caret        = view.send(SCI_GETCURRENTPOS);
        const auto target_start = owner.send(SCI_GETTARGETSTART);
        const auto target_end   = owner.send(SCI_GETTARGETEND);
        if (caret != replacement.size() || target_start != 0 || target_end != test.inserted_length) {
            std::fprintf(stderr, "UTF-8 suffix %s -> %s: caret=%lld, target=[%lld,%lld]\n",
                test.original, test.replacement, (long long)caret, (long long)target_start, (long long)target_end);
        }
        SQ_EXPECT(text_of(view).toUtf8() == replacement);
        SQ_EXPECT(caret == replacement.size());
        SQ_EXPECT(view.send(SCI_GETANCHOR) == replacement.size());
        SQ_EXPECT(target_start == 0);
        SQ_EXPECT(target_end == test.inserted_length);
    }
}

} // namespace

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--bookmark-revisions"))) {
        test_native_bookmark_revisions(SC_MODEVENTMASKALL);
        test_native_bookmark_revisions(0);
        test_minimal_replace_shared_view_coordinates();
        test_minimal_replace_utf8_boundaries();
        test_minimal_replace_preserves_utf8_suffix();
        return g_failures ? 1 : 0;
    }
    if (app.arguments().contains(QStringLiteral("--horizontal-scroll-contract"))) {
        test_horizontal_scroll_survives_edit_and_margin_update();
        test_horizontal_scroll_range_tracks_viewport();
        return g_failures ? 1 : 0;
    }
    if (app.arguments().contains(QStringLiteral("--clipboard-contracts"))) {
        test_cut_clipboard_projection();
        test_line_clipboard_markers_follow_view_policy();
        return g_failures ? 1 : 0;
    }
    if (app.arguments().contains(QStringLiteral("--composition-cancellation"))) {
        test_frozen_preedit_cancellation_preserves_committed_document();
        test_frozen_preedit_cancellation_restores_selection();
        test_frozen_preedit_cancellation_restores_multiple_carets();
        test_preedit_cancellation_survives_document_rebinding();
        return g_failures ? 1 : 0;
    }


    test_handler_absent_preserves_direct_edit();
    test_cursor_tracks_hover_without_clicks();
    test_find_panel_returns_keyboard_focus_to_document();
    test_context_menu_focus_handoff();
    test_context_menu_finds_selected_word();
    test_handler_dispositions_and_reentrant_apply();
    test_handler_snapshot_and_transaction_cleanup();
    test_direct_message_result_conventions();
    test_handler_evaluation_isolation();
    test_direct_status_reports_handler_rejection();
    test_selection_replacement_and_target_return();
    test_replace_all_transaction_grouping();
    test_keyboard_overtype_normalization();
    test_keyboard_delete_back_not_line_preserves_line_start();
    test_keyboard_delete_boundaries_are_no_ops();
    test_keyboard_backspace_unindents_only_blocks_unindent();
    test_direct_delete_back_normalization();
    test_committed_ime_restores_preedit_selection();
    test_frozen_preedit_cancellation_preserves_committed_document();
    test_frozen_preedit_cancellation_restores_selection();
    test_frozen_preedit_cancellation_restores_multiple_carets();
    test_preedit_cancellation_survives_document_rebinding();
    test_ime_queries_exclude_preedit();
    test_ime_point_queries_exclude_preedit();
    test_ime_queries_with_multiple_carets();
    test_ime_queries_with_adjacent_overtype_carets();
    test_ime_native_selection_restored_before_next_event();
    test_ime_replacement_ranges();
    test_ime_selection_and_replacement_are_one_transaction();
    test_ime_commit_continues_preedit();
    test_ime_replacement_continues_preedit();
    test_ime_selection_attribute_follows_commit();
    test_ime_surrounding_selection_handler_dispositions();
    test_ime_changed_preedit_consumes_selection_before_new_selection();
    test_ime_deletion_preserves_composition_origin();
    test_ime_handled_deletion_preserves_projected_selection();
    test_ime_selection_attribute_preserves_direction();
    test_ime_explicit_replacement_handler_dispositions();
    test_ime_replacement_respects_readonly_and_protected_text();
    test_clipboard_and_drop_ingress();
    test_cut_clipboard_projection();
    test_line_clipboard_markers_follow_view_policy();
    test_unsupported_multi_selection_fails_closed();
    test_native_edit_commands_obey_edit_handler_boundary();
    test_anchor_queries_track_selection_anchor();
    test_supplementary_plane_key_text_inserts();
    test_text_changed_notification_coalescing();
    test_rejected_settext_skips_post_actions();
    test_deferred_settext_preserves_edit_outcomes();
    test_deferred_settext_preserves_observer_styling();
    test_find_replace_edit_boundary_outcomes();
    test_native_paste_requires_text_clipboard();
    test_paste_supplied_text_preserves_clipboard();
    test_regex_selection_keeps_document_context();
    test_readonly_notification_covers_direct_messages();
    test_transaction_tracking_survives_unhandled_nested_undo_groups();
    test_native_readonly_settext_preserves_undo();
    test_noop_apply_is_not_reported_as_local_change();
    test_text_changed_is_emitted_after_settext_post_actions();
    test_text_changed_uses_actual_mutations_not_public_notifications();
    test_text_changed_is_scoped_to_logical_operations();
    test_external_replace_and_find_does_not_use_stale_target();
    test_handled_target_replacement_restores_target();
    test_input_method_offsets_use_utf16_units();
    test_ui_and_capture_notifications();
    test_horizontal_scroll_survives_edit_and_margin_update();
    test_horizontal_scroll_range_tracks_viewport();
    test_input_method_geometry_after_composition();
    test_hidden_property_sync_and_observer_edits();
    test_current_selection_preserves_embedded_nul();
    test_document_pointer_updates_text_and_readonly_properties();
    test_readonly_drop_preserves_modify_attempt_notification();
    test_minimal_replace_utf8_boundaries();
    test_minimal_replace_preserves_utf8_suffix();

    if (g_failures != 0) {
        std::fprintf(stderr, "scintillaquick_edit_boundary_test: %d failure(s)\n", g_failures);
        return 1;
    }
    return 0;
}
