// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.
//
// @file ScintillaQuick_item.cpp - Qt Quick item (QQuickItem) that wraps
// ScintillaQuick_core and drives events, input method handling and
// scene-graph rendering. This is NOT a QWidget.

#include <scintillaquick/scintillaquick_item.h>
#include "scintillaquick_core.h"
#include "scintillaquick_dispatch_table.h"
#include "scintillaquick_platqt.h"
#include "scintillaquick_scene_graph_renderer.h"
#include "scintillaquick_text_encoding.h"

// Internal Scintilla headers that are not part of the public
// `scintillaquick_item.h` surface. They are required here for Platform::,
// Scintilla::Internal::Point, and PRectangle references in this TU.
#include "Debugging.h"
#include "Geometry.h"
#include "Platform.h"
#include "Position.h"
#include "Selection.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QInputMethod>
#include <QMetaMethod>
#include <QMetaType>
#include <QPalette>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QScreen>
#include <QSGNode>
#include <QTextFormat>
#include <QTimer>
#include <qqml.h>
#include <QtGlobal>
#include <QPoint>
#include <QPair>
#include <QList>

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <string_view>
#include <utility>

constexpr int k_indicator_input     = static_cast<int>(Scintilla::IndicatorNumbers::Ime);
constexpr int k_indicator_target    = k_indicator_input + 1;
constexpr int k_indicator_converted = k_indicator_input + 2;
constexpr int k_indicator_unknown   = k_indicator_input + 3;

// This translation unit is dominated by Scintilla and Scintilla::Internal
// interop. Keeping those upstream namespaces open avoids burying the local
// logic under qualifiers while repo-owned identifiers still follow the local
// style guide.
using namespace Scintilla;
using namespace Scintilla::Internal;

class ScintillaQuick_item::Render_data
{
public:
    Render_snapshot snapshot;
    Render_frame frame;
    Scene_graph_renderer renderer;
    bool snapshot_dirty                      = true;
    bool static_content_dirty                = true;
    bool style_sync_needed                   = true;
    bool scrolling_update                    = false;
    bool overlay_content_dirty               = true;
    bool update_pending                      = false;
    int previous_first_visible_line     = -1;
    int previous_x_offset               = -1;
    bool caret_capture_valid             = false;
    std::vector<Caret_primitive> captured_caret_primitives;
};

class ScintillaQuick_item::Ime_query_context
{
public:
    Ime_query_context(ScintillaQuick_core& core, Sci::Position caret, Sci::Position anchor);
    bool matches(const Document* document) const;
    void restore_native_selection(ScintillaQuick_core& core) const;
    void capture_deletion(Sci::Position position, Sci::Position length);
    void record_mutation(Sci::Position position, std::string_view text, bool insertion);
    void set_preedit_range(Sci::Position start, Sci::Position end);
    QVariant query(Qt::InputMethodQuery query, const Document* document) const;
    int position_at(const Document* document, Sci::Position position) const;
    bool has_selection() const { return !m_selection.isEmpty(); }
    Sci::Position anchor_position() const { return m_document_anchor; }

private:
    struct Mutation
    {
        Sci::Position position;
        QByteArray text;
        bool insertion;
    };

    Sci::Position utf16_delta(Sci::Position position) const;

    const Document* m_document;
    Selection m_native_selection;
    QString m_surrounding;
    QString m_selection;
    int m_cursor;
    int m_anchor;
    Sci::Position m_document_start;
    Sci::Position m_document_anchor;
    Sci::Position m_preedit_start = Sci::invalidPosition;
    Sci::Position m_preedit_end = Sci::invalidPosition;
    std::vector<Mutation> m_mutations;
    QByteArray m_deleted_text;
};

namespace
{

constexpr int k_margin_count = SC_MAX_MARGIN + 1;
// Scintilla uses positive command IDs for its own menu entries.
constexpr int k_context_find = -1;

bool edit_handler_query_is_safe(unsigned int message)
{
    if (!scene_graph_message_is_known_read_only(message)) {
        return false;
    }

    switch (message) {
        case SCI_BEGINUNDOACTION:
        case SCI_ENDUNDOACTION:
        case SCI_SETTARGETRANGE:
        case SCI_GETDIRECTFUNCTION:
        case SCI_GETDIRECTSTATUSFUNCTION:
        case SCI_GETDIRECTPOINTER:
        case SCI_GETDOCPOINTER:
        case SCI_GETCHARACTERPOINTER:
        case SCI_GETRANGEPOINTER:
            return false;
        default:
            return true;
    }
}

bool edit_handler_event_is_blocked(QEvent::Type type)
{
    switch (type) {
        case QEvent::KeyPress:
        case QEvent::KeyRelease:
        case QEvent::Shortcut:
        case QEvent::ShortcutOverride:
        case QEvent::FocusIn:
        case QEvent::FocusOut:
        case QEvent::Enter:
        case QEvent::Leave:
        case QEvent::HoverEnter:
        case QEvent::HoverLeave:
        case QEvent::HoverMove:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseButtonDblClick:
        case QEvent::MouseMove:
        case QEvent::Wheel:
        case QEvent::TabletMove:
        case QEvent::TabletPress:
        case QEvent::TabletRelease:
        case QEvent::NativeGesture:
        case QEvent::Gesture:
        case QEvent::GestureOverride:
        case QEvent::ContextMenu:
        case QEvent::InputMethod:
        case QEvent::DragEnter:
        case QEvent::DragMove:
        case QEvent::DragLeave:
        case QEvent::Drop:
        case QEvent::TouchBegin:
        case QEvent::TouchUpdate:
        case QEvent::TouchEnd:
        case QEvent::TouchCancel:
            return true;
        default:
            return false;
    }
}

bool edit_handler_event_should_be_ignored(QEvent::Type type)
{
    return type == QEvent::DragEnter ||
        type == QEvent::DragMove ||
        type == QEvent::DragLeave ||
        type == QEvent::Drop;
}

// `scene_graph_update_request` and `scene_graph_update_request_info_t` live in
// src/core/scintillaquick_dispatch_table.h (included above) so that they can be
// covered by dedicated unit tests without spinning up a Qt Quick window. They
// are reachable here via the file-scope `using namespace Scintilla::Internal;`
// above.

void register_notification_metatypes()
{
    static const int snapshot_type_id =
        qRegisterMetaType<ScintillaQuick_notification>("ScintillaQuick_notification");
    static const int position_type_id =
        qRegisterMetaType<Scintilla::Position>("Scintilla::Position");
    static const int modification_flags_type_id =
        qRegisterMetaType<Scintilla::ModificationFlags>("Scintilla::ModificationFlags");
    static const int fold_level_type_id =
        qRegisterMetaType<Scintilla::FoldLevel>("Scintilla::FoldLevel");

    (void)snapshot_type_id;
    (void)position_type_id;
    (void)modification_flags_type_id;
    (void)fold_level_type_id;
}

bool copy_byte_count(uptr_t byte_count, qsizetype& result)
{
    if (byte_count > static_cast<uptr_t>(std::numeric_limits<qsizetype>::max())) {
        return false;
    }

    result = static_cast<qsizetype>(byte_count);
    return true;
}

bool copy_position_byte_count(Position byte_count, qsizetype& result)
{
    if (byte_count < 0) {
        return false;
    }

    return copy_byte_count(static_cast<uptr_t>(byte_count), result);
}

QByteArray copy_nul_terminated_bytes(const char* text)
{
    return text ? QByteArray(text) : QByteArray();
}

bool macro_lparam_contract_is_numeric(Message message)
{
    switch (message) {
        case Message::DeleteRange:
        case Message::SetSel:
        case Message::LineScroll:
        case Message::ScrollRange:
        case Message::SetTargetRange:
        case Message::CallTipSetHlt:
        case Message::ShowLines:
        case Message::HideLines:
        case Message::BraceHighlight:
        case Message::CopyRange:
        case Message::SetSelection:
        case Message::FindIndicatorShow:
        case Message::FindIndicatorFlash:
        case Message::Colourise:
            return true;

        default:
            return false;
    }
}

// Owned copy of a notification's text payload, taken while `NotificationData::text`
// and `NotificationData::length` still describe Scintilla's own buffer.
struct notification_text_t
{
    QByteArray bytes;
    bool       available = false;
};

notification_text_t notification_text_payload(const NotificationData& scn)
{
    notification_text_t payload;

    switch (scn.nmhdr.code) {
        case Notification::Modified: {
            payload.available = scn.text != nullptr;
            qsizetype byte_count = 0;
            if (scn.text && scn.length > 0 && copy_position_byte_count(scn.length, byte_count)) {
                payload.bytes = QByteArray(scn.text, byte_count);
            }
            break;
        }

        case Notification::UserListSelection:
        case Notification::AutoCSelection:
        case Notification::AutoCCompleted:
        case Notification::AutoCSelectionChange:
        case Notification::URIDropped:
            payload.available = scn.text != nullptr;
            payload.bytes     = copy_nul_terminated_bytes(scn.text);
            break;

        default:
            break;
    }

    return payload;
}

void copy_macro_lparam_payload(
    const NotificationData& scn,
    ScintillaQuick_notification& snapshot)
{
    switch (scn.message) {
        case Message::AddText:
        case Message::AppendText: {
            snapshot.lParamKind = ScintillaQuick_lparam_kind::Text;
            if (scn.lParam == 0) {
                break;
            }
            const char* const payload = reinterpret_cast<const char*>(scn.lParam);
            qsizetype byte_count = 0;
            if (copy_byte_count(scn.wParam, byte_count)) {
                snapshot.lParamText = QByteArray(payload, byte_count);
                snapshot.lParamTextAvailable = true;
            }
            break;
        }

        case Message::ReplaceSel:
        case Message::InsertText:
        case Message::SearchNext:
        case Message::SearchPrev:
            snapshot.lParamKind = ScintillaQuick_lparam_kind::Text;
            if (scn.lParam == 0) {
                break;
            }
            {
                const char* const payload = reinterpret_cast<const char*>(scn.lParam);
                snapshot.lParamText = copy_nul_terminated_bytes(payload);
                snapshot.lParamTextAvailable = true;
            }
            break;

        default:
            if (macro_lparam_contract_is_numeric(scn.message)) {
                snapshot.lParamKind = ScintillaQuick_lparam_kind::Numeric;
                snapshot.lParamValue = scn.lParam;
            }
            break;
    }
}

void copy_notification_lparam_payload(
    const NotificationData& scn,
    ScintillaQuick_notification& snapshot)
{
    switch (scn.nmhdr.code) {
        case Notification::AutoCSelection:
        case Notification::AutoCCompleted:
        case Notification::AutoCSelectionChange:
        case Notification::UserListSelection:
            snapshot.lParamKind = ScintillaQuick_lparam_kind::Numeric;
            snapshot.lParamValue = scn.lParam;
            break;

        case Notification::MacroRecord:
            copy_macro_lparam_payload(scn, snapshot);
            break;

        default:
            break;
    }
}

ScintillaQuick_notification notification_snapshot_from(
    const NotificationData&    scn,
    const notification_text_t& text)
{
    ScintillaQuick_notification snapshot;
    snapshot.hwndFrom = reinterpret_cast<uptr_t>(scn.nmhdr.hwndFrom);
    snapshot.idFrom = scn.nmhdr.idFrom;
    snapshot.code = scn.nmhdr.code;
    snapshot.position = scn.position;
    snapshot.ch = scn.ch;
    snapshot.modifiers = scn.modifiers;
    snapshot.modificationType = scn.modificationType;
    snapshot.length = scn.length;
    snapshot.linesAdded = scn.linesAdded;
    snapshot.message = scn.message;
    snapshot.wParam = scn.wParam;
    snapshot.line = scn.line;
    snapshot.foldLevelNow = scn.foldLevelNow;
    snapshot.foldLevelPrev = scn.foldLevelPrev;
    snapshot.margin = scn.margin;
    snapshot.listType = scn.listType;
    snapshot.x = scn.x;
    snapshot.y = scn.y;
    snapshot.token = scn.token;
    snapshot.annotationLinesAdded = scn.annotationLinesAdded;
    snapshot.updated = scn.updated;
    snapshot.listCompletionMethod = scn.listCompletionMethod;
    snapshot.characterSource = scn.characterSource;

    snapshot.textAvailable = text.available;
    snapshot.text          = text.bytes;
    copy_notification_lparam_payload(scn, snapshot);
    return snapshot;
}

template <typename Dispatch, typename Apply_update>
sptr_t dispatch_scintilla_message(
    unsigned int i_message,
    uptr_t       w_param,
    sptr_t       l_param,
    Dispatch&&   dispatch,
    Apply_update&& apply_update)
{
    const sptr_t result = std::forward<Dispatch>(dispatch)(
        static_cast<Message>(i_message), w_param, l_param);
    std::forward<Apply_update>(apply_update)(scene_graph_update_request(i_message));
    return result;
}

QString text_for_visual_line(const Visual_line_frame& line)
{
    QString text;
    for (const Text_run& run : line.text_runs) {
        text += run.text;
    }
    return text;
}

// Qt delivers key text as UTF-16. A supplementary-plane code point appears
// as a surrogate pair whose first QChar is a high surrogate, which isPrint()
// rejects; judge printability by the first full code point instead.
bool starts_with_printable_character(const QString& text)
{
    if (text.isEmpty()) {
        return false;
    }
    const QChar first = text.front();
    if (first.isHighSurrogate() && text.size() > 1 && text[1].isLowSurrogate()) {
        return QChar::isPrint(QChar::surrogateToUcs4(first, text[1]));
    }
    return first.isPrint();
}

Gutter_band margin_background_for(const ViewStyle& view_style, int margin, QRectF rect, int pattern_phase)
{
    const MarginStyle& margin_style = view_style.ms[margin];
    Gutter_band band;
    band.rect = rect;
    if (margin_style.style != MarginType::Number && margin_style.ShowsFolding()) {
        const ColourRGBA base = view_style.selbarlight == ColourRGBA(0xff, 0xff, 0xff)
            ? view_style.selbar : view_style.selbarlight;
        band.color = QColorFromColourRGBA(view_style.foldmarginColour.value_or(base));
        band.pattern_color = QColorFromColourRGBA(
            view_style.foldmarginHighlightColour.value_or(view_style.selbarlight));
        band.pattern_phase = pattern_phase;
        return band;
    }

    switch (margin_style.style) {
        case MarginType::Back:   band.color = QColorFromColourRGBA(view_style.styles[StyleDefault].back); break;
        case MarginType::Fore:   band.color = QColorFromColourRGBA(view_style.styles[StyleDefault].fore); break;
        case MarginType::Colour: band.color = QColorFromColourRGBA(margin_style.back); break;
        default:                band.color = QColorFromColourRGBA(view_style.styles[StyleLineNumber].back); break;
    }
    return band;
}

}

ScintillaQuick_item::ScintillaQuick_item(QQuickItem* parent)
    : QQuickItem(parent)
    , m_updates_enabled(true)
    , m_logical_width(0)
    , m_logical_height(0)
    , m_input_method_hints(Qt::ImhNone)
    , m_last_touch_press_time(-1)
    , m_core(new ScintillaQuick_core(this))
    , m_preedit_pos(-1)
    , m_render_data(std::make_unique<Render_data>())
{
    register_notification_metatypes();
    m_find_panel_font = QGuiApplication::font();

    setAcceptedMouseButtons(Qt::AllButtons);
    setAcceptTouchEvents(true);
    setFlag(QQuickItem::ItemAcceptsInputMethod, true);
    setFlag(QQuickItem::ItemIsFocusScope, true);
    setFlag(QQuickItem::ItemHasContents, true);
    setFlag(QQuickItem::ItemAcceptsDrops, true);
    setFlag(QQuickItem::ItemClipsChildrenToShape, true);
    setClip(true);

    m_elapsed_timer.start();

    // All IME indicators drawn in same colour, blue, with different patterns
    const ColourRGBA colourIME(0, 0, UCHAR_MAX);
    m_core->vs.indicators[k_indicator_unknown]   = Indicator(IndicatorStyle::Hidden, colourIME);
    m_core->vs.indicators[k_indicator_input]     = Indicator(IndicatorStyle::Dots, colourIME);
    m_core->vs.indicators[k_indicator_converted] = Indicator(IndicatorStyle::CompositionThick, colourIME);
    m_core->vs.indicators[k_indicator_target]    = Indicator(IndicatorStyle::StraightBox, colourIME);

    connect(m_core, SIGNAL(notifyParent(Scintilla::NotificationData)), this,
        SLOT(notifyParent(Scintilla::NotificationData)));

    connect(m_core, &ScintillaQuick_core::horizontalRangeChanged, this, [this](int maximum, int page) {
        set_horizontal_scroll_state(maximum, page, static_cast<int>(send(SCI_GETXOFFSET)));
        emit horizontalRangeChanged(maximum, page);
    });
    connect(m_core, &ScintillaQuick_core::horizontalScrolled, this, [this](int value) {
        set_horizontal_scroll_state(m_horizontal_scroll_max, m_horizontal_scroll_page, value);
        emit horizontalScrolled(value);
    });
    connect(m_core, &ScintillaQuick_core::verticalRangeChanged, this, [this](int maximum, int page) {
        set_vertical_scroll_state(maximum, page, static_cast<int>(send(SCI_GETFIRSTVISIBLELINE)));
        emit verticalRangeChanged(maximum, page);
    });
    connect(m_core, &ScintillaQuick_core::verticalScrolled, this, [this](int value) {
        set_vertical_scroll_state(m_vertical_scroll_max, m_vertical_scroll_page, value);
        emit verticalScrolled(value);
    });

    connect(m_core, SIGNAL(notifyChange()), this, SIGNAL(notifyChange()));

    connect(m_core, SIGNAL(command(Scintilla::uptr_t, Scintilla::sptr_t)), this,
        SIGNAL(command(Scintilla::uptr_t, Scintilla::sptr_t)));

    connect(m_core, SIGNAL(aboutToCopy(QMimeData*)), this, SIGNAL(aboutToCopy(QMimeData*)));

    connect(m_core, SIGNAL(cursorPositionChanged()), this,
        SIGNAL(cursorPositionChanged())); // needed to update markers on android platform

    send(SCI_SETLAYOUTCACHE, SC_CACHE_PAGE);
    send(SCI_SETSCROLLWIDTHTRACKING, 1);
}

ScintillaQuick_item::~ScintillaQuick_item()
{
    invalidate_save_fences();
    // Tell the core to stop all of its timers and disconnect from the
    // clipboard before the ScintillaQuick_item subobject finishes
    // destructing. `m_core` is a child QObject (parented to `this`) and
    // Qt will destroy it as part of ~QObject(), which runs AFTER this
    // derived destructor body. Without this step, a queued timerEvent
    // or clipboard SelectionChanged slot can reach `m_core` between the
    // derived teardown and Qt's child-deletion pass and dispatch into
    // a sliced-down QQuickItem.
    if (m_core) {
        m_core->prepare_for_owner_destruction();
    }
}

void ScintillaQuick_item::apply_scene_graph_update_request(
    bool scroll_width_reset,
    bool needed,
    bool static_content_dirty,
    bool needs_style_sync,
    bool scrolling) const
{
    ScintillaQuick_item* self = const_cast<ScintillaQuick_item*>(this);

    if (scroll_width_reset) {
        self->reset_tracked_scroll_width();
    }
    if (needed) {
        const bool needs_property_sync = static_content_dirty || needs_style_sync || scrolling;
        if (needs_property_sync) {
            self->request_property_sync();
        }
        self->request_scene_graph_update(static_content_dirty, needs_style_sync, scrolling);
    }
}

sptr_t ScintillaQuick_item::send(
    unsigned int i_message,
    uptr_t       w_param,
    sptr_t       l_param) const
{
    return send_with_outcome(i_message, w_param, l_param).message_result;
}

ScintillaQuick_item::Edit_dispatch_outcome ScintillaQuick_item::send_with_outcome(
    unsigned int i_message,
    uptr_t       w_param,
    sptr_t       l_param) const
{
    ScintillaQuick_item* self = const_cast<ScintillaQuick_item*>(this);

    // Coalesced property-change emission: actual text mutations and readonly
    // transitions observed while a batch is open only set dirty flags; the
    // outermost batch exit flushes once. Known read-only queries skip the
    // batch entirely so the hot render/query path stays cheap; a mutation
    // observed through such a message (a table misclassification) still
    // flushes immediately from record_actual_text_mutation().
    const bool needs_batch = !scene_graph_message_is_known_read_only(i_message);
    if (needs_batch) {
        begin_property_batch();
    }
    const auto batch_guard = qScopeGuard([this, needs_batch] {
        if (needs_batch) {
            end_property_batch();
        }
    });

    Edit_dispatch_outcome outcome;
    if (self->m_evaluating_edit_handler > 0 &&
        !edit_handler_query_is_safe(i_message))
    {
        self->dispatch_scintilla_message_raw(
            SCI_SETSTATUS,
            static_cast<uptr_t>(Status::Failure),
            0);
        outcome.intercepted = true;
        outcome.disposition = ScintillaQuick_edit_disposition::REJECTED;
        return outcome;
    }

    // An actual mutation observed through Editor::NotifyModified() proves a
    // local document change; neither the message kind, the readonly flag,
    // nor the fact that a handler callback ran is a reliable proxy.
    const std::uint64_t generation_at_entry = m_mutation_generation;

    if (self->m_applying_handled_edit == 0 &&
        self->dispatch_direct_edit_message(i_message, w_param, l_param, outcome))
    {
        outcome.local_document_changed = m_mutation_generation != generation_at_entry;
        return outcome;
    }

    // Scintilla raises no notification for readonly transitions or document
    // swaps, so track them at the dispatch boundary to keep the Qt property
    // contract intact for direct SCI_SETREADONLY / SCI_SETDOCPOINTER calls.
    const bool track_readonly =
        i_message == SCI_SETREADONLY || i_message == SCI_SETDOCPOINTER;
    const bool was_readonly      = track_readonly && m_core->pdoc->IsReadOnly();
    const Document* doc_at_entry =
        i_message == SCI_SETDOCPOINTER ? m_core->pdoc : nullptr;

    outcome.intercepted  = false;
    outcome.disposition  = ScintillaQuick_edit_disposition::DECLINED;
    outcome.message_result = dispatch_scintilla_message_raw(i_message, w_param, l_param);
    outcome.local_document_changed = m_mutation_generation != generation_at_entry;

    if (track_readonly && m_core->pdoc->IsReadOnly() != was_readonly) {
        m_readonly_dirty = true;
    }
    if (doc_at_entry && m_core->pdoc != doc_at_entry) {
        m_text_dirty = true;
    }
    return outcome;
}

sptr_t ScintillaQuick_item::dispatch_scintilla_message_raw(
    unsigned int i_message,
    uptr_t       w_param,
    sptr_t       l_param) const
{
    auto apply_update_request = [this](const scene_graph_update_request_info_t& request) {
        apply_scene_graph_update_request(
            request.scroll_width_reset,
            request.needed,
            request.static_content_dirty,
            request.needs_style_sync,
            request.scrolling);
    };

    return dispatch_scintilla_message(
        i_message,
        w_param,
        l_param,
        [this](Message message, uptr_t w, sptr_t l) {
            return m_core->WndProc(message, w, l);
        },
        apply_update_request);
}

sptr_t ScintillaQuick_item::sends(
    unsigned int i_message,
    uptr_t       w_param,
    const char*  s) const
{
    return ScintillaQuick_item::send(
        i_message,
        w_param,
        reinterpret_cast<sptr_t>(s));
}

void ScintillaQuick_item::set_edit_handler(ScintillaQuick_edit_handler handler)
{
    m_edit_handler = std::move(handler);
}

bool ScintillaQuick_item::edit_handler_active() const
{
    return static_cast<bool>(m_edit_handler);
}

std::uint64_t ScintillaQuick_item::edit_transaction_id()
{
    if (m_active_edit_transaction_id != 0) {
        return m_active_edit_transaction_id;
    }

    const std::uint64_t transaction_id = m_next_edit_transaction_id++;
    if (m_next_edit_transaction_id == 0) {
        m_next_edit_transaction_id = 1;
    }
    return transaction_id;
}

void ScintillaQuick_item::begin_edit_transaction()
{
    if (m_edit_transaction_depth++ == 0) {
        m_active_edit_transaction_id = edit_transaction_id();
    }
}

void ScintillaQuick_item::end_edit_transaction()
{
    if (m_edit_transaction_depth <= 0) {
        return;
    }
    if (--m_edit_transaction_depth == 0) {
        m_active_edit_transaction_id = 0;
    }
}

ScintillaQuick_edit_disposition ScintillaQuick_item::dispatch_edit(
    ScintillaQuick_edit_replacement replacement)
{
    return dispatch_edit_span({&replacement, 1});
}

ScintillaQuick_edit_disposition ScintillaQuick_item::dispatch_edits(
    std::vector<ScintillaQuick_edit_replacement> replacements)
{
    return dispatch_edit_span(replacements);
}

ScintillaQuick_edit_disposition ScintillaQuick_item::dispatch_edit_span(
    std::span<const ScintillaQuick_edit_replacement> replacements,
    bool copy_selection)
{
    if (!m_edit_handler) {
        return ScintillaQuick_edit_disposition::DECLINED;
    }
    if (m_evaluating_edit_handler > 0) {
        dispatch_scintilla_message_raw(
            SCI_SETSTATUS,
            static_cast<uptr_t>(Status::Failure),
            0);
        return ScintillaQuick_edit_disposition::REJECTED;
    }

    ScintillaQuick_edit_transaction transaction;
    transaction.transaction_id = edit_transaction_id();
    transaction.replacements   = replacements;

    ScintillaQuick_edit_handler active_handler;
    try {
        // A handler may clear or replace the registered handler while it runs.
        // Invoke a snapshot so the active callable remains alive until return.
        active_handler = m_edit_handler;
    }
    catch (...) {
        dispatch_scintilla_message_raw(
            SCI_SETSTATUS,
            static_cast<uptr_t>(Status::Failure),
            0);
        return ScintillaQuick_edit_disposition::REJECTED;
    }

    ScintillaQuick_edit_result result;
    std::unique_ptr<QMimeData> clipboard_data;
    ++m_evaluating_edit_handler;
    try {
        result = active_handler(transaction);
        if (result.disposition == ScintillaQuick_edit_disposition::HANDLED && copy_selection) {
            // Observers need the selection's pre-edit projection. Keep their
            // editor queries in the evaluation phase, then publish after apply.
            SelectionText selected_text;
            m_core->CopySelectionRange(&selected_text);
            clipboard_data = m_core->prepare_clipboard_data(selected_text);
        }
    }
    catch (...) {
        result.disposition = ScintillaQuick_edit_disposition::REJECTED;
        dispatch_scintilla_message_raw(
            SCI_SETSTATUS,
            static_cast<uptr_t>(Status::Failure),
            0);
    }
    --m_evaluating_edit_handler;

    switch (result.disposition) {
        case ScintillaQuick_edit_disposition::DECLINED:
        case ScintillaQuick_edit_disposition::HANDLED:
        case ScintillaQuick_edit_disposition::REJECTED:
            break;
        default:
            result.disposition = ScintillaQuick_edit_disposition::REJECTED;
            dispatch_scintilla_message_raw(
                SCI_SETSTATUS,
                static_cast<uptr_t>(Status::Failure),
                0);
            break;
    }

    if (result.disposition == ScintillaQuick_edit_disposition::REJECTED) {
        dispatch_scintilla_message_raw(
            SCI_SETSTATUS,
            static_cast<uptr_t>(Status::Failure),
            0);
    }

    if (result.disposition == ScintillaQuick_edit_disposition::HANDLED && result.apply) {
        ++m_applying_handled_edit;
        try {
            result.apply(*this);
        }
        catch (...) {
            std::terminate();
        }
        --m_applying_handled_edit;
    }
    if (clipboard_data) {
        QGuiApplication::clipboard()->setMimeData(clipboard_data.release());
    }

    return result.disposition;
}

bool ScintillaQuick_item::single_stream_replacement(
    QByteArray                     inserted_text,
    ScintillaQuick_edit_replacement& replacement,
    bool                           overtype) const
{
    if (m_core->pdoc->IsReadOnly() ||
        m_core->sel.Count() != 1 ||
        m_core->sel.selType != Selection::SelTypes::stream)
    {
        return false;
    }

    const SelectionRange& selection = m_core->sel.RangeMain();
    if (selection.caret.VirtualSpace() != 0 || selection.anchor.VirtualSpace() != 0) {
        return false;
    }

    replacement.position       = selection.Start().Position();
    replacement.deleted_length = selection.Length();
    replacement.inserted_text  = std::move(inserted_text);
    if (overtype && replacement.deleted_length == 0 &&
        replacement.position < m_core->pdoc->Length() &&
        !m_core->pdoc->IsPositionInLineEnd(replacement.position))
    {
        replacement.deleted_length = m_core->pdoc->LenChar(replacement.position);
    }

    return !m_core->RangeContainsProtected(
        replacement.position,
        replacement.position + replacement.deleted_length);
}

bool ScintillaQuick_item::ime_commit_replacements(
    const QInputMethodEvent&                      event,
    std::vector<ScintillaQuick_edit_replacement>& replacements) const
{
    ScintillaQuick_edit_replacement selection;
    if (!single_stream_replacement({}, selection) || event.replacementLength() < 0) {
        return false;
    }

    const QByteArray committed_text = m_core->BytesForDocument(event.commitString());
    if (event.replacementStart() == 0 && event.replacementLength() == 0) {
        selection.inserted_text = committed_text;
        replacements.push_back(std::move(selection));
        return true;
    }

    // Qt removes the selection first, then measures the replacement in UTF-16
    // units around the preedit origin. Resolve both sides without changing the
    // document: the edit handler must see the entire transaction before it runs.
    const Sci::Position selection_start = selection.position;
    const Sci::Position selection_end   = selection_start + selection.deleted_length;
    const auto relative_position = [&](qint64 offset) {
        if (!std::in_range<Sci::Position>(offset)) {
            return Sci::invalidPosition;
        }
        return m_core->pdoc->GetRelativePositionUTF16(
            offset > 0 ? selection_end : selection_start,
            static_cast<Sci::Position>(offset));
    };
    const Sci::Position replacement_start = relative_position(event.replacementStart());
    const Sci::Position replacement_end = relative_position(
        static_cast<qint64>(event.replacementStart()) + event.replacementLength());
    if (replacement_start < 0 || replacement_end < replacement_start ||
        m_core->RangeContainsProtected(replacement_start, replacement_end))
    {
        return false;
    }

    const auto without_selection = [&](Sci::Position position) {
        return position > selection_start ? position - selection.deleted_length : position;
    };
    ScintillaQuick_edit_replacement replacement{
        without_selection(replacement_start),
        without_selection(replacement_end) - without_selection(replacement_start),
        committed_text,
    };
    if (selection.deleted_length > 0) {
        replacements.push_back(std::move(selection));
    }
    replacements.push_back(std::move(replacement));
    return true;
}

ScintillaQuick_item::Delete_key_replacement_result ScintillaQuick_item::delete_key_replacement(
    Message                         command,
    ScintillaQuick_edit_replacement& replacement) const
{
    if (!single_stream_replacement({}, replacement)) {
        return Delete_key_replacement_result::UNSUPPORTED;
    }
    if (replacement.deleted_length > 0) {
        return Delete_key_replacement_result::REPLACEMENT;
    }

    const Position caret = replacement.position;
    if (command == Message::DeleteBack || command == Message::DeleteBackNotLine) {
        if (caret <= 0) {
            return Delete_key_replacement_result::NO_OP;
        }

        const Line line = m_core->pdoc->SciLineFromPosition(caret);
        if (command == Message::DeleteBackNotLine &&
            m_core->pdoc->LineStart(line) == caret)
        {
            return Delete_key_replacement_result::NO_OP;
        }

        const int column = m_core->pdoc->GetColumn(caret);
        if (dispatch_scintilla_message_raw(SCI_GETBACKSPACEUNINDENTS, 0, 0) != 0 &&
            column <= m_core->pdoc->GetLineIndentation(line) &&
            column > 0)
        {
            return Delete_key_replacement_result::UNSUPPORTED;
        }

        const Position previous = caret >= 2 && m_core->pdoc->IsCrLf(caret - 2)
            ? caret - 2
            : m_core->pdoc->NextPosition(caret, -1);
        if (previous < 0 || previous >= caret) {
            return Delete_key_replacement_result::UNSUPPORTED;
        }
        replacement.position       = previous;
        replacement.deleted_length = caret - previous;
    }
    else
    if (command == Message::Clear) {
        if (caret >= m_core->pdoc->Length()) {
            return Delete_key_replacement_result::NO_OP;
        }
        replacement.deleted_length = m_core->pdoc->LenChar(caret);
    }
    else {
        return Delete_key_replacement_result::UNSUPPORTED;
    }

    if (m_core->RangeContainsProtected(
            replacement.position,
            replacement.position + replacement.deleted_length))
    {
        return Delete_key_replacement_result::UNSUPPORTED;
    }
    return Delete_key_replacement_result::REPLACEMENT;
}

bool ScintillaQuick_item::stream_paste_replacement(
    const QMimeData*                 mime_data,
    ScintillaQuick_edit_replacement& replacement) const
{
    if (!single_stream_replacement({}, replacement) ||
        m_core->multiPasteMode != MultiPaste::Once ||
        !m_core->mime_data_paste_is_stream(mime_data, replacement.deleted_length == 0))
    {
        return false;
    }

    replacement.inserted_text = m_core->stream_paste_bytes(mime_data->text());
    return true;
}

void ScintillaQuick_item::paste_text(const QString& text)
{
    if (text.isEmpty()) {
        return;
    }
    QMimeData data;
    data.setText(QString(text).replace(QChar::Null, QLatin1Char(' ')));
    with_property_batch([&] { paste_supplied_or_primary(&data); });
}

void ScintillaQuick_item::paste_supplied_or_primary(const QMimeData* supplied)
{
    // A declining edit handler can replace the primary selection. Reacquire
    // its borrowed MIME data before passing it to the native paste operation.
    const auto data = [supplied] {
        return supplied ? supplied : QGuiApplication::clipboard()->mimeData(QClipboard::Selection);
    };
    if (m_evaluating_edit_handler > 0) {
        dispatch_scintilla_message_raw(SCI_SETSTATUS, static_cast<uptr_t>(Status::Failure), 0);
        return;
    }
    auto disposition = ScintillaQuick_edit_disposition::DECLINED;
    if (m_applying_handled_edit == 0 && edit_handler_active()) {
        ScintillaQuick_edit_replacement replacement;
        if (!stream_paste_replacement(data(), replacement)) {
            dispatch_scintilla_message_raw(SCI_SETSTATUS, static_cast<uptr_t>(Status::Failure), 0);
            return;
        }
        disposition = dispatch_edit(std::move(replacement));
        if (disposition == ScintillaQuick_edit_disposition::REJECTED) {
            return;
        }
    }
    if (disposition == ScintillaQuick_edit_disposition::DECLINED && !m_core->pdoc->IsReadOnly()) {
        m_core->PasteFromMimeData(data());
        // SCI_PASTE also updates the column used by Up and Down.
        if (supplied && m_core->caretSticky != CaretSticky::On) {
            m_core->SetLastXChosen();
        }
    }
    cursorChangedUpdateMarker();
    request_scene_graph_update(true, true, false);
}

bool ScintillaQuick_item::document_edit_message(unsigned int i_message) const
{
    switch (i_message) {
        case SCI_ADDTEXT:
        case SCI_ADDSTYLEDTEXT:
        case SCI_INSERTTEXT:
        case SCI_APPENDTEXT:
        case SCI_CLEARALL:
        case SCI_DELETERANGE:
        case SCI_CUT:
        case SCI_PASTE:
        case SCI_CLEAR:
        case SCI_REPLACESEL:
        case SCI_REPLACETARGET:
        case SCI_REPLACETARGETRE:
        case SCI_REPLACETARGETMINIMAL:
        case SCI_REPLACERECTANGULAR:
        case SCI_SETTEXT:
        case SCI_CONVERTEOLS:
        case SCI_SETLINEINDENTATION:
        case SCI_TAB:
        case SCI_BACKTAB:
        case SCI_NEWLINE:
        case SCI_FORMFEED:
        case SCI_CUTALLOWLINE:
        case SCI_LINEINDENT:
        case SCI_LINEDEDENT:
        case SCI_LINECUT:
        case SCI_LINEDELETE:
        case SCI_LINETRANSPOSE:
        case SCI_LINEREVERSE:
        case SCI_LINEDUPLICATE:
        case SCI_SELECTIONDUPLICATE:
        case SCI_LOWERCASE:
        case SCI_UPPERCASE:
        case SCI_LINESJOIN:
        case SCI_LINESSPLIT:
        case SCI_DELWORDLEFT:
        case SCI_DELWORDRIGHT:
        case SCI_DELWORDRIGHTEND:
        case SCI_DELLINELEFT:
        case SCI_DELLINERIGHT:
        case SCI_DELETEBACK:
        case SCI_DELETEBACKNOTLINE:
        case SCI_MOVESELECTEDLINESUP:
        case SCI_MOVESELECTEDLINESDOWN:
        case SCI_AUTOCSELECT:
        case SCI_AUTOCCOMPLETE:
        case SCI_UNDO:
        case SCI_REDO:
            return true;
        default:
            return false;
    }
}

bool ScintillaQuick_item::dispatch_direct_edit_message(
    unsigned int           i_message,
    uptr_t                 w_param,
    sptr_t                 l_param,
    Edit_dispatch_outcome& outcome)
{
    // Undo-group delimiters are tracked centrally, independent of whether an
    // edit handler is installed at the moment they arrive: a nested group
    // that begins while the handler is temporarily absent must not make a
    // still-open outer group lose its transaction identity.
    if (i_message == SCI_BEGINUNDOACTION) {
        begin_edit_transaction();
        outcome.intercepted    = true;
        outcome.message_result = dispatch_scintilla_message_raw(i_message, w_param, l_param);
        return true;
    }
    if (i_message == SCI_ENDUNDOACTION) {
        end_edit_transaction();
        outcome.intercepted    = true;
        outcome.message_result = dispatch_scintilla_message_raw(i_message, w_param, l_param);
        return true;
    }

    if (!m_edit_handler) {
        return false;
    }

    outcome.intercepted = true;

    ScintillaQuick_edit_replacement replacement;
    sptr_t handled_result = 0;
    bool normalized = false;

    switch (i_message) {
        case SCI_SETTEXT: {
            const char* text = reinterpret_cast<const char*>(l_param);
            if (text && !m_core->pdoc->IsReadOnly()) {
                replacement.position       = 0;
                replacement.deleted_length = m_core->pdoc->Length();
                replacement.inserted_text  = QByteArray(text);
                normalized = true;
                handled_result = 1;
            }
            break;
        }

        case SCI_ADDTEXT: {
            qsizetype byte_count = 0;
            const char* text = reinterpret_cast<const char*>(l_param);
            if (copy_byte_count(w_param, byte_count) && text && !m_core->pdoc->IsReadOnly()) {
                replacement.position      = m_core->CurrentPosition();
                replacement.inserted_text = QByteArray(text, byte_count);
                normalized = true;
            }
            break;
        }

        case SCI_APPENDTEXT: {
            qsizetype byte_count = 0;
            const char* text = reinterpret_cast<const char*>(l_param);
            if (copy_byte_count(w_param, byte_count) && text && !m_core->pdoc->IsReadOnly()) {
                replacement.position      = m_core->pdoc->Length();
                replacement.inserted_text = QByteArray(text, byte_count);
                normalized = true;
            }
            break;
        }

        case SCI_INSERTTEXT: {
            const char* text = reinterpret_cast<const char*>(l_param);
            Position position = static_cast<Position>(w_param);
            if (position == -1) {
                position = m_core->CurrentPosition();
            }
            if (text && position >= 0 && position <= m_core->pdoc->Length() &&
                !m_core->pdoc->IsReadOnly())
            {
                replacement.position      = position;
                replacement.inserted_text = QByteArray(text);
                normalized = true;
            }
            break;
        }

        case SCI_DELETERANGE: {
            const Position position = static_cast<Position>(w_param);
            const Position length   = static_cast<Position>(l_param);
            const Position document_length = m_core->pdoc->Length();
            if (position >= 0 && position <= document_length &&
                length > 0 && length <= document_length - position &&
                !m_core->pdoc->IsReadOnly())
            {
                replacement.position       = position;
                replacement.deleted_length = length;
                normalized = true;
            }
            break;
        }

        case SCI_REPLACESEL: {
            const char* text = reinterpret_cast<const char*>(l_param);
            if (text && !m_core->pdoc->IsReadOnly() &&
                m_core->sel.Count() == 1 &&
                m_core->sel.selType == Selection::SelTypes::stream &&
                m_core->sel.RangeMain().caret.VirtualSpace() == 0 &&
                m_core->sel.RangeMain().anchor.VirtualSpace() == 0)
            {
                const SelectionRange& selection = m_core->sel.RangeMain();
                const bool protected_selection = m_core->RangeContainsProtected(
                    selection.Start().Position(),
                    selection.End().Position());
                replacement.position = protected_selection
                    ? selection.caret.Position()
                    : selection.Start().Position();
                replacement.deleted_length = protected_selection ? 0 : selection.Length();
                replacement.inserted_text = QByteArray(text);
                normalized = true;
            }
            break;
        }

        case SCI_CUT:
        case SCI_CLEAR:
            normalized = single_stream_replacement({}, replacement) &&
                replacement.deleted_length > 0;
            break;

        case SCI_PASTE:
            normalized = stream_paste_replacement(
                QGuiApplication::clipboard()->mimeData(),
                replacement);
            break;

        case SCI_DELETEBACK:
            if (!m_core->ac.Active()) {
                normalized = delete_key_replacement(Message::DeleteBack, replacement) ==
                    Delete_key_replacement_result::REPLACEMENT;
            }
            break;

        case SCI_REPLACETARGET:
        case SCI_REPLACETARGETRE: {
            const char* text = reinterpret_cast<const char*>(l_param);
            qsizetype byte_count = 0;
            if (w_param == std::numeric_limits<uptr_t>::max()) {
                if (text) {
                    replacement.inserted_text = QByteArray(text);
                    normalized = true;
                }
            }
            else
            if (copy_byte_count(w_param, byte_count) && (byte_count == 0 || text)) {
                replacement.inserted_text = QByteArray(text ? text : "", byte_count);
                normalized = true;
            }
            if (!normalized || m_core->pdoc->IsReadOnly() ||
                m_core->targetRange.start.VirtualSpace() != 0)
            {
                normalized = false;
                break;
            }

            replacement.position       = m_core->targetRange.start.Position();
            replacement.deleted_length = m_core->targetRange.Length();
            if (i_message == SCI_REPLACETARGETRE) {
                Position expanded_length = replacement.inserted_text.size();
                const char* expanded = m_core->pdoc->SubstituteByPosition(
                    replacement.inserted_text.constData(),
                    &expanded_length);
                if (!expanded) {
                    normalized = false;
                    break;
                }
                replacement.inserted_text = QByteArray(expanded, expanded_length);
            }
            handled_result = replacement.inserted_text.size();
            break;
        }

        default:
            break;
    }

    if (!normalized) {
        if (document_edit_message(i_message)) {
            outcome.disposition = ScintillaQuick_edit_disposition::REJECTED;
            dispatch_scintilla_message_raw(
                SCI_SETSTATUS,
                static_cast<uptr_t>(Status::Failure),
                0);
            outcome.message_result = 0;
            return true;
        }
        return false;
    }

    const std::uint64_t generation_before_apply = m_mutation_generation;
    const ScintillaQuick_edit_disposition disposition =
        dispatch_edit_span({&replacement, 1}, i_message == SCI_CUT);
    if (disposition == ScintillaQuick_edit_disposition::DECLINED) {
        return false;
    }
    outcome.disposition = disposition;
    if (disposition == ScintillaQuick_edit_disposition::REJECTED) {
        outcome.message_result = 0;
        return true;
    }
    if ((i_message == SCI_REPLACETARGET || i_message == SCI_REPLACETARGETRE) &&
        m_mutation_generation != generation_before_apply)
    {
        // The target postcondition belongs to the message, independently of
        // which editing messages the model used to apply its replacement.
        m_core->targetRange = SelectionSegment(
            SelectionPosition(replacement.position),
            SelectionPosition(replacement.position + replacement.inserted_text.size()));
    }

    // A handler that reported HANDLED without an apply callback claims to
    // have dealt with the edit externally; the local document is unchanged.
    // When an apply callback did run, whether the local document actually
    // changed is decided by the mutation generation observed across this
    // dispatch frame in send_with_outcome(), not by the callback having run.
    outcome.message_result = handled_result;
    return true;
}

void ScintillaQuick_item::request_scene_graph_update(
    bool static_content_dirty,
    bool needs_style_sync,
    bool scrolling)
{
    if (m_core && m_core->needUpdateUI != Update::None) {
        m_core->QueueIdleWork(WorkItems::updateUI);
    }
    if (!m_render_data || !m_updates_enabled) {
        return;
    }

    m_render_data->snapshot_dirty        = true;
    m_render_data->static_content_dirty  = m_render_data->static_content_dirty || static_content_dirty;
    m_render_data->style_sync_needed     = m_render_data->style_sync_needed || needs_style_sync;
    m_render_data->scrolling_update      = m_render_data->scrolling_update || scrolling;
    m_render_data->overlay_content_dirty = true;
    if (m_render_data->update_pending) {
        return;
    }
    m_render_data->update_pending = true;
    polish();
    update();
}

void ScintillaQuick_item::scrollRow(int delta_lines)
{
    int current_line = m_core->TopLineOfMain();
    scrollVertical(current_line + delta_lines);
}

void ScintillaQuick_item::scrollColumn(int delta_columns)
{
    int current_column_in_pixel = send(SCI_GETXOFFSET);
    int new_value = current_column_in_pixel + delta_columns * getCharWidth();
    if (new_value < 0) {
        new_value = 0;
    }
    // Go through scrollHorizontal() rather than SCI_SETXOFFSET so the
    // horizontal scroll signal is emitted on the Qt side.
    scrollHorizontal(new_value);
}

void ScintillaQuick_item::cmdContextMenu(int menu_id)
{
    if (menu_id == k_context_find) {
        showFind();
        return;
    }
    if (edit_handler_active()) {
        constexpr int k_context_cut    = 12;
        constexpr int k_context_paste  = 14;
        constexpr int k_context_delete = 15;
        switch (menu_id) {
            case k_context_cut:
                send(SCI_CUT);
                return;
            case k_context_paste:
                send(SCI_PASTE);
                return;
            case k_context_delete:
                send(SCI_CLEAR);
                return;
            default:
                break;
        }
    }
    with_property_batch([&] {
        m_core->Command(menu_id);
    });
}

void ScintillaQuick_item::enableUpdate(bool enable)
{
    m_updates_enabled = enable;
    if (m_updates_enabled) {
        request_scene_graph_update();
    }
}

void ScintillaQuick_item::scrollHorizontal(int value)
{
    m_core->HorizontalScrollTo(std::clamp(value, 0, m_horizontal_scroll_max));
    syncQuickViewProperties();
    request_scene_graph_update(true, false, false);
}

void ScintillaQuick_item::scrollVertical(int value)
{
    m_core->ScrollTo(std::clamp(value, 0, m_vertical_scroll_max));
    request_scene_graph_update(true, false, true);
}

bool ScintillaQuick_item::event(QEvent* event)
{
    if (m_evaluating_edit_handler > 0 && edit_handler_event_is_blocked(event->type())) {
        dispatch_scintilla_message_raw(
            SCI_SETSTATUS,
            static_cast<uptr_t>(Status::Failure),
            0);
        event->setAccepted(!edit_handler_event_should_be_ignored(event->type()));
        return true;
    }

    // Events drive m_core directly, bypassing send(); the batch coalesces
    // property signals across the complete event dispatch (including the
    // key-press branch below and the handlers QQuickItem::event() invokes).
    return with_property_batch([&] {
        if (event->type() == QEvent::KeyPress) {
            // Circumvent the tab focus convention.
            auto* key = static_cast<QKeyEvent*>(event);
            keyPressEvent(key);
#ifdef Q_OS_WASM
            // The browser can move DOM focus after Qt consumes Tab (indent
            // or switch Find fields). Restore Qt's text input once traversal
            // completes, only if the same editor still owns keyboard focus.
            if (key->isAccepted() && (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab)) {
                if (auto* target = qobject_cast<ScintillaQuick_item*>(QGuiApplication::focusObject())) {
                    QTimer::singleShot(0, target, [target] {
                        if (QGuiApplication::focusObject() == target) {
                            QGuiApplication::inputMethod()->show();
                        }
                    });
                }
            }
#endif
            return event->isAccepted();
        }
        return QQuickItem::event(event);
    });
}

namespace
{

bool isWheelEventHorizontal(QWheelEvent* event)
{
    return event->angleDelta().y() == 0;
}

int wheelEventYDelta(QWheelEvent* event)
{
    return event->angleDelta().y();
}

}

void ScintillaQuick_item::wheelEvent(QWheelEvent* event)
{
    if (isWheelEventHorizontal(event)) {
        QQuickItem::wheelEvent(event);
    }
    else
    if (event->modifiers() & Qt::ControlModifier) {
        // Zoom! We play with the font sizes in the styles.
        // Number of steps/line is ignored, we just care if sizing up or down
        if (wheelEventYDelta(event) > 0) {
            m_core->KeyCommand(Message::ZoomIn);
        }
        else {
            m_core->KeyCommand(Message::ZoomOut);
        }
        syncQuickViewProperties();
        request_scene_graph_update(true, true, false);
        event->accept();
    }
    else {
        // Scroll
        int lines_to_scroll = 3;
        if (event->angleDelta().y() > 0) {
            scrollVertical(m_core->topLine - lines_to_scroll);
        }
        else {
            scrollVertical(m_core->topLine + lines_to_scroll);
        }
        event->accept();
    }
}

void ScintillaQuick_item::focusInEvent(QFocusEvent * event)
{
    m_core->SetFocusState(true);

    QQuickItem::focusInEvent(event);
    request_scene_graph_update(false, false, false);
}

void ScintillaQuick_item::focusOutEvent(QFocusEvent * event)
{
    m_core->SetFocusState(false);

    QQuickItem::focusOutEvent(event);
    request_scene_graph_update(false, false, false);
}

void ScintillaQuick_item::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);

    // trigger resize handling only if the size of the control has changed
    // no update is needed for a position change
    if (newGeometry.width()  != oldGeometry.width() ||
        newGeometry.height() != oldGeometry.height())
    {
        if (newGeometry.width() != oldGeometry.width()) {
            // Resizing changes the viewport floor, not measured line widths.
            reset_tracked_scroll_width(false);
        }
        m_core->ChangeSize();
        emit resized();

        request_scene_graph_update(true, true, false);
    }

    updateFindPanelGeometry();
}

void ScintillaQuick_item::keyPressEvent(QKeyEvent * event)
{
    if (handle_find_navigation_key(event)) {
        return;
    }
    const bool control_shortcut =
        event->modifiers().testFlag(Qt::ControlModifier) &&
        !event->modifiers().testFlag(Qt::AltModifier);
    if (control_shortcut && event->key() == Qt::Key_F) {
        showFind();
        event->accept();
        return;
    }
    if (control_shortcut && event->key() == Qt::Key_H) {
        showFindReplace();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && findPanelVisible()) {
        hideFindPanel();
        event->accept();
        return;
    }

    bool view_changed = false;

    // All keystrokes containing the meta modifier are
    // assumed to be shortcuts not handled by scintilla.
    if (event->modifiers() & Qt::MetaModifier) {
        QQuickItem::keyPressEvent(event);
        emit keyPressed(event);
        return;
    }

    int key = 0;
    switch (event->key()) {
        case Qt::Key_Down:          key = SCK_DOWN;     break;
        case Qt::Key_Up:            key = SCK_UP;       break;
        case Qt::Key_Left:          key = SCK_LEFT;     break;
        case Qt::Key_Right:         key = SCK_RIGHT;    break;
        case Qt::Key_Home:          key = SCK_HOME;     break;
        case Qt::Key_End:           key = SCK_END;      break;
        case Qt::Key_PageUp:        key = SCK_PRIOR;    break;
        case Qt::Key_PageDown:      key = SCK_NEXT;     break;
        case Qt::Key_Delete:        key = SCK_DELETE;   break;
        case Qt::Key_Insert:        key = SCK_INSERT;   break;
        case Qt::Key_Escape:        key = SCK_ESCAPE;   break;
        case Qt::Key_Backspace:     key = SCK_BACK;     break;
        case Qt::Key_Plus:          key = SCK_ADD;      break;
        case Qt::Key_Minus:         key = SCK_SUBTRACT; break;
        case Qt::Key_Backtab:       // fall through
        case Qt::Key_Tab:           key = SCK_TAB;      break;
        case Qt::Key_Enter:         // fall through
        case Qt::Key_Return:        key = SCK_RETURN;   break;
        case Qt::Key_Control:       key = 0;            break;
        case Qt::Key_Alt:           key = 0;            break;
        case Qt::Key_Shift:         key = 0;            break;
        case Qt::Key_Meta:          key = 0;            break;
        default:                    key = event->key(); break;
    }

#ifdef Q_OS_ANDROID
    // do not use the current state, because a key event could also be triggered by the input context menu as meta
    // keyboard event ! --> needed for edit context menu on android platform
    bool shift = event->modifiers() & Qt::ShiftModifier;
    bool ctrl  = event->modifiers() & Qt::ControlModifier;
    bool alt   = event->modifiers() & Qt::AltModifier;
#else
    bool shift = event->modifiers() & Qt::ShiftModifier;
    bool ctrl  = event->modifiers() & Qt::ControlModifier;
    bool alt   = event->modifiers() & Qt::AltModifier;
#endif

    if (edit_handler_active()) {
        const KeyMod modifiers = ModifierFlags(shift, ctrl, alt);
        const Message mapped_command = m_core->kmap.Find(
            static_cast<Keys>(key),
            modifiers);
        const bool input = (!ctrl || alt)
#ifndef Q_OS_MAC
            && (!alt || ctrl)
#endif
            ;
        const bool inserts_printable =
            mapped_command == static_cast<Message>(0) &&
            input &&
            starts_with_printable_character(event->text());
        const bool edit_command =
            inserts_printable ||
            mapped_command == Message::NewLine ||
            mapped_command == Message::DeleteBack ||
            mapped_command == Message::DeleteBackNotLine ||
            mapped_command == Message::Clear ||
            mapped_command == Message::Cut ||
            mapped_command == Message::Paste;

        if ((edit_command || document_edit_message(static_cast<unsigned int>(mapped_command))) &&
            m_core->ac.Active())
        {
            dispatch_scintilla_message_raw(
                SCI_SETSTATUS,
                static_cast<uptr_t>(Status::Failure),
                0);
            event->accept();
            emit keyPressed(event);
            return;
        }

        if (edit_command) {
            ScintillaQuick_edit_replacement replacement;
            bool normalized = false;
            if (inserts_printable) {
                normalized = single_stream_replacement(
                    m_core->BytesForDocument(event->text()),
                    replacement,
                    m_core->inOverstrike);
            }
            else
            if (mapped_command == Message::NewLine) {
                QByteArray eol;
                switch (m_core->pdoc->eolMode) {
                    case EndOfLine::CrLf: eol = QByteArray("\r\n", 2); break;
                    case EndOfLine::Cr:   eol = QByteArray("\r", 1);   break;
                    default:              eol = QByteArray("\n", 1);   break;
                }
                normalized = single_stream_replacement(std::move(eol), replacement);
            }
            else
            if (mapped_command == Message::DeleteBack ||
                mapped_command == Message::DeleteBackNotLine ||
                mapped_command == Message::Clear)
            {
                const Delete_key_replacement_result delete_result =
                    delete_key_replacement(mapped_command, replacement);
                if (delete_result == Delete_key_replacement_result::NO_OP) {
                    event->accept();
                    emit keyPressed(event);
                    return;
                }
                normalized = delete_result == Delete_key_replacement_result::REPLACEMENT;
            }
            else
            if (mapped_command == Message::Cut) {
                normalized = single_stream_replacement({}, replacement) &&
                    replacement.deleted_length > 0;
            }
            else
            if (mapped_command == Message::Paste) {
                normalized = stream_paste_replacement(
                    QGuiApplication::clipboard()->mimeData(),
                    replacement);
            }

            if (!normalized) {
                dispatch_scintilla_message_raw(
                    SCI_SETSTATUS,
                    static_cast<uptr_t>(Status::Failure),
                    0);
                event->accept();
                emit keyPressed(event);
                return;
            }

            const ScintillaQuick_edit_disposition disposition =
                dispatch_edit_span({&replacement, 1}, mapped_command == Message::Cut);
            if (disposition != ScintillaQuick_edit_disposition::DECLINED) {
                if (disposition == ScintillaQuick_edit_disposition::HANDLED) {
                    cursorChangedUpdateMarker();
                    request_scene_graph_update(false, false, false);
                }
                event->accept();
                emit keyPressed(event);
                return;
            }
        }
        else
        if (document_edit_message(static_cast<unsigned int>(mapped_command))) {
            dispatch_scintilla_message_raw(
                SCI_SETSTATUS,
                static_cast<uptr_t>(Status::Failure),
                0);
            event->accept();
            emit keyPressed(event);
            return;
        }
    }

    bool consumed = false;
    bool added = m_core->KeyDownWithModifiers(
        static_cast<Keys>(key),
        ModifierFlags(shift, ctrl, alt),
        &consumed) != 0;
    if (!consumed) {
        consumed = added;
    }
    view_changed = consumed;

    if (!consumed) {
        // Don't insert text if the control key was pressed unless
        // it was pressed in conjunction with alt for AltGr emulation.
        bool input = (!ctrl || alt);

        // Additionally, on non-mac platforms, don't insert text
        // if the alt key was pressed unless control is also present.
        // On mac alt can be used to insert special characters.
#ifndef Q_OS_MAC
        input &= (!alt || ctrl);
#endif

        QString text = event->text();
        if (input && starts_with_printable_character(text)) {
            QByteArray utext = m_core->BytesForDocument(text);
            m_core->InsertCharacter(std::string_view(utext.data(), utext.size()), CharacterSource::DirectInput);
            view_changed = true;
        }
        else {
            event->ignore();
        }
    }

    if (view_changed) {
        cursorChangedUpdateMarker();
        request_scene_graph_update(false, false, false);
    }

    emit keyPressed(event);
}

#if !defined(Q_OS_MAC) && !defined(Q_OS_WIN)
static int modifierTranslated(int sciModifier)
{
    switch (sciModifier) {
        case SCMOD_SHIFT: return Qt::ShiftModifier;
        case SCMOD_CTRL:  return Qt::ControlModifier;
        case SCMOD_ALT:   return Qt::AltModifier;
        case SCMOD_SUPER: return Qt::MetaModifier;
        default:          return 0;
    }
}
#endif

void ScintillaQuick_item::mousePressEvent(QMouseEvent * event)
{
    Point pos = PointFromQPoint(event->pos());

    emit buttonPressed(event);

    auto finish_consumed_press = [this, event]() {
        clear_find_field_focus(Qt::MouseFocusReason);
        forceActiveFocus();
        emit enableScrollViewInteraction(false);
        event->setAccepted(true);
    };

    if (event->button() == Qt::MiddleButton &&
        QGuiApplication::clipboard()->supportsSelection())
    {
        SelectionPosition selPos = m_core->SPositionFromLocation(
            pos, false, false, m_core->UserVirtualSpace());
        m_core->sel.Clear();
        m_core->SetSelection(selPos, selPos);
        paste_supplied_or_primary(nullptr);
        finish_consumed_press();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        // Scintilla consumes automatic fold clicks without a MarginClick
        // notification. Refresh the cached rows and markers even when the
        // scroll position stays fixed. Ordinary clicks only need overlays.
        const int margin = FlagSet(m_core->foldAutomatic, AutomaticFold::Click)
            ? m_core->vs.MarginFromLocation(pos) : -1;
        const bool fold_click = margin >= 0 && m_core->vs.ms[margin].sensitive &&
            m_core->vs.ms[margin].ShowsFolding();
        m_core->ButtonDownWithModifiers(pos, m_elapsed_timer.elapsed(), ModifiersOfMouse());

        cursorChangedUpdateMarker();
        request_scene_graph_update(fold_click, fold_click, false);
    }

    if (event->button() == Qt::RightButton) {
        m_core->RightButtonDownWithModifiers(pos, m_elapsed_timer.elapsed(), ModifiersOfKeyboard());

        Point ctx_global = PointFromQPoint(event->globalPosition().toPoint());
        Point ctx_pt     = PointFromQPoint(event->pos());
        if (!m_core->PointInSelection(ctx_pt)) {
            m_core->SetEmptySelection(m_core->PositionFromLocation(ctx_pt));
        }
        // A popup saves the focused item for restoration when it closes.
        finish_consumed_press();
        request_scene_graph_update(false, false, false);
        if (m_core->ShouldDisplayPopup(ctx_pt)) {
            m_core->ContextMenu(ctx_global);
        }
        return;
    }

    finish_consumed_press();
}

void ProcessScintillaContextMenu(
    Scintilla::Internal::Point                     pt,
    const Scintilla::Internal::Window&             w,
    const QList<QPair<QString, QPair<int, bool>>>& menu)
{
    ScintillaQuick_item* qt_object = static_cast<ScintillaQuick_item*>(w.GetID());

    emit qt_object->clearContextMenu();
    for (const QPair<QString, QPair<int, bool>>& item : menu) {
        if (item.first.size() > 0) {
            emit qt_object->addToContextMenu(item.second.first, item.first, item.second.second);
        }
    }
    if (qt_object->hasFindSelection()) {
        emit qt_object->addToContextMenu(k_context_find, QStringLiteral("Find"), true);
    }

    QPoint point(pt.x, pt.y);
    emit qt_object->showContextMenu(point);
}

void ScintillaQuick_item::mouseReleaseEvent(QMouseEvent * event)
{
    const QPoint point = event->pos();
    if (event->button() == Qt::LeftButton) {
        m_core->ButtonUpWithModifiers(PointFromQPoint(point), m_elapsed_timer.elapsed(), ModifiersOfKeyboard());
    }

    const sptr_t pos  = send(SCI_POSITIONFROMPOINT, point.x(), point.y());
    const sptr_t line = send(SCI_LINEFROMPOSITION, pos);
    int modifiers = QGuiApplication::keyboardModifiers();

    emit textAreaClicked(line, modifiers);
    emit buttonReleased(event);

    emit enableScrollViewInteraction(true);
    request_scene_graph_update(false, false, false);

    event->setAccepted(true);
}

void ScintillaQuick_item::mouseDoubleClickEvent(QMouseEvent * event)
{
    // Scintilla does its own double-click detection.
    Q_UNUSED(event);
}

void ScintillaQuick_item::mouseMoveEvent(QMouseEvent * event)
{
    Point pos  = PointFromQPoint(event->pos());

    const int previous_first_visible_line = static_cast<int>(send(SCI_GETFIRSTVISIBLELINE));
    const int previous_x_offset           = static_cast<int>(send(SCI_GETXOFFSET));

    m_core->ButtonMoveWithModifiers(pos, m_elapsed_timer.elapsed(), ModifiersOfMouse());

    cursorChangedUpdateMarker();
    const int current_first_visible_line = static_cast<int>(send(SCI_GETFIRSTVISIBLELINE));
    const int current_x_offset           = static_cast<int>(send(SCI_GETXOFFSET));
    const bool vertical_scroll_changed   = current_first_visible_line != previous_first_visible_line;
    const bool horizontal_scroll_changed = current_x_offset != previous_x_offset;
    if (vertical_scroll_changed || horizontal_scroll_changed) {
        syncQuickViewProperties();
        request_scene_graph_update(true, false, vertical_scroll_changed);
    }
    else {
        request_scene_graph_update();
    }

    event->setAccepted(true);
}

void ScintillaQuick_item::dragEnterEvent(QDragEnterEvent * event)
{
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
    else
    if (event->mimeData()->hasText()) {
        event->acceptProposedAction();

        Point point = PointFromQPoint(event->position().toPoint());
        m_core->DragEnter(point);
    }
    else {
        event->ignore();
    }
}

void ScintillaQuick_item::dragLeaveEvent(QDragLeaveEvent* /* event */)
{
    m_core->DragLeave();
}

void ScintillaQuick_item::dragMoveEvent(QDragMoveEvent * event)
{
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
    else
    if (event->mimeData()->hasText()) {
        event->acceptProposedAction();

        Point point = PointFromQPoint(event->position().toPoint());
        m_core->DragMove(point);
    }
    else {
        event->ignore();
    }
}

void ScintillaQuick_item::dropEvent(QDropEvent * event)
{
    // Both the handler path and the native path can mutate the document;
    // batch the whole event so property signals flush once the drop is
    // fully processed (dropEvent may also be reached without passing
    // through event(), e.g. from test harnesses).
    with_property_batch([&] {
    if (event->mimeData()->hasUrls()) {
        m_core->DropUrls(event->mimeData());
        event->acceptProposedAction();
    }
    else
    if (event->mimeData()->hasText()) {
        Point point = PointFromQPoint(event->position().toPoint());
        bool move = (event->source() == this && event->proposedAction() == Qt::MoveAction);
        if (edit_handler_active()) {
            if (move) {
                m_core->mark_drop_inside();
            }
            const SelectionPosition drop_position = m_core->SPositionFromLocation(
                point, false, false, m_core->UserVirtualSpace());
            const bool simple_drop =
                drop_position.VirtualSpace() == 0 &&
                m_core->sel.Count() == 1 &&
                m_core->sel.selType == Selection::SelTypes::stream &&
                m_core->sel.RangeMain().caret.VirtualSpace() == 0 &&
                m_core->sel.RangeMain().anchor.VirtualSpace() == 0 &&
                m_core->mime_data_paste_is_stream(event->mimeData(), false) &&
                !m_core->pdoc->IsReadOnly();
            if (!simple_drop) {
                dispatch_scintilla_message_raw(
                    SCI_SETSTATUS,
                    static_cast<uptr_t>(Status::Failure),
                    0);
                event->ignore();
                return;
            }

            std::vector<ScintillaQuick_edit_replacement> replacements;
            const QByteArray text = m_core->drop_text_bytes(event->mimeData()->text());
            const SelectionRange& selection = m_core->sel.RangeMain();
            const Position selection_start = selection.Start().Position();
            const Position selection_length = selection.Length();
            Position insertion_position = drop_position.Position();
            if (move) {
                if (insertion_position >= selection_start &&
                    insertion_position <= selection_start + selection_length)
                {
                    event->ignore();
                    return;
                }
                if (m_core->RangeContainsProtected(
                        selection_start,
                        selection_start + selection_length))
                {
                    event->ignore();
                    return;
                }
                replacements.push_back({selection_start, selection_length, {}});
                if (insertion_position > selection_start) {
                    insertion_position -= selection_length;
                }
            }
            replacements.push_back({insertion_position, 0, text});

            const ScintillaQuick_edit_disposition disposition =
                dispatch_edits(std::move(replacements));
            if (disposition != ScintillaQuick_edit_disposition::DECLINED) {
                if (disposition == ScintillaQuick_edit_disposition::HANDLED) {
                    cursorChangedUpdateMarker();
                    request_scene_graph_update(true, true, false);
                    event->acceptProposedAction();
                }
                else {
                    event->ignore();
                }
                return;
            }
        }
        // Native path: let Scintilla process the drop so that a readonly
        // document still raises SCN_MODIFYATTEMPTRO through
        // Document::CheckReadOnly(). Accept the drop only when it actually
        // changed the local document; an internal move dropped back onto its
        // own selection is a Scintilla-level no-op that must still count as
        // accepted so the source does not delete the dragged text itself.
        const SelectionPosition drop_position = m_core->SPositionFromLocation(
            point, false, false, m_core->UserVirtualSpace());
        const bool internal_noop_move =
            move && m_core->PositionInSelection(drop_position.Position());
        const std::uint64_t mutations_before = m_mutation_generation;
        m_core->Drop(point, event->mimeData(), move);
        if (m_mutation_generation != mutations_before || internal_noop_move) {
            event->acceptProposedAction();
        }
        else {
            event->ignore();
        }
    }
    else {
        event->ignore();
    }
    });
}

bool ScintillaQuick_item::IsHangul(const QChar qchar)
{
    unsigned int unicode = qchar.unicode();
    // Korean character ranges used for preedit chars.
    // http://www.programminginkorean.com/programming/hangul-in-unicode/
    const bool hangul_jamo            = (0x1100 <= unicode && unicode <= 0x11FF);
    const bool hangul_compatible_jamo = (0x3130 <= unicode && unicode <= 0x318F);
    const bool hangul_jamo_extended_a = (0xA960 <= unicode && unicode <= 0xA97F);
    const bool hangul_jamo_extended_b = (0xD7B0 <= unicode && unicode <= 0xD7FF);
    const bool hangul_syllable        = (0xAC00 <= unicode && unicode <= 0xD7A3);
    return
        hangul_jamo            ||
        hangul_compatible_jamo ||
        hangul_syllable        ||
        hangul_jamo_extended_a ||
        hangul_jamo_extended_b;
}

void ScintillaQuick_item::MoveImeCarets(Scintilla::Position offset)
{
    // Move carets relatively by bytes
    for (size_t r = 0; r < m_core->sel.Count(); r++) {
        const Sci::Position positionInsert = m_core->sel.Range(r).Start().Position();
        m_core->sel.Range(r).caret.SetPosition(positionInsert + offset);
        m_core->sel.Range(r).anchor.SetPosition(positionInsert + offset);
    }
}

void ScintillaQuick_item::DrawImeIndicator(int indicator, int len)
{
    // Emulate the visual style of IME characters with indicators.
    // Draw an indicator on the character before caret by the character bytes of len
    // so it should be called after InsertCharacter().
    // It does not affect caret positions.
    if (indicator < INDICATOR_CONTAINER || indicator > INDICATOR_MAX) {
        return;
    }
    m_core->pdoc->DecorationSetCurrentIndicator(indicator);
    for (size_t r = 0; r < m_core->sel.Count(); r++) {
        const Sci::Position positionInsert = m_core->sel.Range(r).Start().Position();
        m_core->pdoc->DecorationFillRange(positionInsert - len, 1, len);
    }
}

static int bounded_ime_length(Sci::Position length)
{
    if (length <= 0) {
        return 0;
    }
    const Sci::Position max_int = static_cast<Sci::Position>(std::numeric_limits<int>::max());
    return static_cast<int>(std::min(length, max_int));
}

// Qt input-method positions are UTF-16 code-unit offsets while Scintilla
// positions are UTF-8 byte offsets. Convert a document byte position into a
// signed UTF-16 offset relative to `base` (negative when the position lies
// before the base, e.g. an anchor in a preceding paragraph).
static int utf16_offset_from(const Document* pdoc, Sci::Position base, Sci::Position position)
{
    if (position >= base) {
        return bounded_ime_length(pdoc->CountUTF16(base, position));
    }
    return -bounded_ime_length(pdoc->CountUTF16(position, base));
}

namespace
{

QByteArray ime_bytes_in_range(const Document* document, Sci::Position start, Sci::Position end)
{
    QByteArray text(end - start, Qt::Uninitialized);
    document->GetCharRange(text.data(), start, end - start);
    return text;
}

QString ime_text_in_range(const Document* document, Sci::Position start, Sci::Position end)
{
    return scintillaquick::decode_utf8_body(ime_bytes_in_range(document, start, end));
}

}

ScintillaQuick_item::Ime_query_context::Ime_query_context(
    ScintillaQuick_core& core, Sci::Position caret, Sci::Position anchor)

:
    m_document(core.pdoc),
    m_native_selection(core.sel),
    m_document_start(core.pdoc->ParaUp(caret)),
    m_document_anchor(anchor)
{
    const Sci::Position end = core.pdoc->ParaDown(caret);
    m_surrounding = ime_text_in_range(core.pdoc, m_document_start, end);
    m_selection  = ime_text_in_range(core.pdoc, std::min(caret, anchor), std::max(caret, anchor));
    m_cursor     = utf16_offset_from(core.pdoc, m_document_start, caret);
    m_anchor     = utf16_offset_from(core.pdoc, m_document_start, anchor);
}

bool ScintillaQuick_item::Ime_query_context::matches(const Document* document) const
{
    return m_document == document && document->TentativeActive();
}

void ScintillaQuick_item::Ime_query_context::restore_native_selection(ScintillaQuick_core& core) const
{
    if (m_document == core.pdoc) {
        core.sel = m_native_selection;
    }
}

void ScintillaQuick_item::Ime_query_context::capture_deletion(Sci::Position position, Sci::Position length)
{
    // Scintilla's post-delete payload can be null when undo collection is off.
    m_deleted_text = ime_bytes_in_range(m_document, position, position + length);
}

void ScintillaQuick_item::Ime_query_context::record_mutation(
    Sci::Position position, std::string_view text, bool insertion)
{
    QByteArray bytes = insertion
        ? QByteArray(text.data(), (qsizetype)text.size())
        : std::move(m_deleted_text);
    const auto length = (Sci::Position)bytes.size();
    m_mutations.push_back({position, std::move(bytes), insertion});
    if (insertion) {
        // The committed paragraph begins before preedit inserted at its
        // first character; a surrounding selection's anchor follows it.
        if (m_document_start > position) {
            m_document_start += length;
        }
        if (m_document_anchor >= position) {
            m_document_anchor += length;
        }
    }
    else {
        m_document_start -= std::clamp(m_document_start - position, Sci::Position(0), length);
        m_document_anchor -= std::clamp(m_document_anchor - position, Sci::Position(0), length);
    }
}

void ScintillaQuick_item::Ime_query_context::set_preedit_range(Sci::Position start, Sci::Position end)
{
    m_preedit_start = start;
    m_preedit_end = end;
}

Sci::Position ScintillaQuick_item::Ime_query_context::utf16_delta(Sci::Position position) const
{
    // Undo only the coordinate effect of tentative edits. This also accounts
    // for overtype and additional carets without copying the whole document
    // or mutating Scintilla while Qt is querying it.
    Sci::Position delta = 0;
    for (auto it = m_mutations.rbegin(); it != m_mutations.rend(); ++it) {
        if (position <= it->position) {
            continue;
        }
        const Sci::Position length = it->insertion
            ? std::min(position - it->position, (Sci::Position)it->text.size())
            : (Sci::Position)it->text.size();
        const auto units = scintillaquick::decode_utf8_body(QByteArrayView(it->text).first(length)).size();
        position += it->insertion ? -length : length;
        delta    += it->insertion ? -units  : units;
    }
    return delta;
}

QVariant ScintillaQuick_item::Ime_query_context::query(
    Qt::InputMethodQuery query, const Document* document) const
{
    switch (query) {
        case Qt::ImCursorPosition:   return m_cursor;
        case Qt::ImAnchorPosition:   return m_anchor;
        case Qt::ImSurroundingText:  return m_surrounding;
        case Qt::ImCurrentSelection: return m_selection;
        case Qt::ImTextBeforeCursor: return m_surrounding.left(m_cursor);
        case Qt::ImTextAfterCursor:  return m_surrounding.mid(m_cursor);
        case Qt::ImAbsolutePosition:
            // Overtype at an adjacent caret can delete through the original
            // composition boundary. The paragraph start remains unambiguous.
            return bounded_ime_length(
                document->CountUTF16(0, m_document_start) + utf16_delta(m_document_start) + m_cursor);
        default:
            return {};
    }
}

int ScintillaQuick_item::Ime_query_context::position_at(
    const Document* document, Sci::Position position) const
{
    // All points in the main preedit represent its logical origin, including
    // an endpoint shared with an adjacent secondary preedit.
    if (m_preedit_start >= 0 && position >= m_preedit_start && position <= m_preedit_end) {
        return m_cursor;
    }
    const Sci::Position offset =
        utf16_offset_from(document, m_document_start, position) +
        utf16_delta(position) - utf16_delta(m_document_start);
    return offset >= 0 ? bounded_ime_length(offset) : -bounded_ime_length(-offset);
}

const ScintillaQuick_item::Ime_query_context* ScintillaQuick_item::ime_query_context() const
{
    return m_ime_query_context && m_ime_query_context->matches(m_core->pdoc)
        ? m_ime_query_context.get()
        : nullptr;
}

static std::pair<int, int> clamped_ime_attribute_range(int start, int length, int limit)
{
    const long long bounded_limit = std::max(0, limit);
    long long begin = static_cast<long long>(start);
    long long end = begin + static_cast<long long>(length);
    if (end < begin) {
        std::swap(begin, end);
    }

    begin = std::clamp(begin, 0LL, bounded_limit);
    end = std::clamp(end, 0LL, bounded_limit);
    if (end < begin) {
        end = begin;
    }

    return {static_cast<int>(begin), static_cast<int>(end - begin)};
}

static int clamped_ime_position(long long position, int limit)
{
    return static_cast<int>(std::clamp(
        position,
        0LL,
        static_cast<long long>(std::max(0, limit))));
}

static int GetImeCaretPos(QInputMethodEvent * event, int preedit_length)
{
    foreach (QInputMethodEvent::Attribute attr, event->attributes()) {
        if (attr.type == QInputMethodEvent::Cursor) {
            return clamped_ime_position(attr.start, preedit_length);
        }
    }
    return 0;
}

static std::vector<int> MapImeIndicators(QInputMethodEvent * event)
{
    const int preedit_length = event->preeditString().size();
    std::vector<int> ime_indicator(preedit_length, k_indicator_unknown);
    foreach (QInputMethodEvent::Attribute attr, event->attributes()) {
        if (attr.type == QInputMethodEvent::TextFormat) {
            QTextFormat format = attr.value.value<QTextFormat>();
            QTextCharFormat char_format = format.toCharFormat();

            int indicator = k_indicator_unknown;
            switch (char_format.underlineStyle()) {
                case QTextCharFormat::NoUnderline: // win32, linux
                    indicator = k_indicator_target;
                    break;
                case QTextCharFormat::SingleUnderline: // osx
                case QTextCharFormat::DashUnderline:   // win32, linux
                    indicator = k_indicator_input;
                    break;
                case QTextCharFormat::DotLine:
                case QTextCharFormat::DashDotLine:
                case QTextCharFormat::WaveUnderline:
                case QTextCharFormat::SpellCheckUnderline:
                    indicator = k_indicator_converted;
                    break;

                default:
                    indicator = k_indicator_unknown;
            }

            if (format.hasProperty(QTextFormat::BackgroundBrush)) // win32, linux
                indicator = k_indicator_target;

#ifdef Q_OS_OSX
            if (char_format.underlineStyle() == QTextCharFormat::SingleUnderline) {
                QColor uc = char_format.underlineColor();
                if (uc.lightness() < 2) { // osx
                    indicator = k_indicator_target;
                }
            }
#endif

            const auto [range_start, range_length] =
                clamped_ime_attribute_range(attr.start, attr.length, preedit_length);
            const int range_end = range_start + range_length;
            for (int i = range_start; i < range_end; i++) {
                ime_indicator[i] = indicator;
            }
        }
    }
    return ime_indicator;
}

void ScintillaQuick_item::inputMethodEvent(QInputMethodEvent * event)
{
    process_input_method_event(event, false);
}

void ScintillaQuick_item::cancel_input_method_composition()
{
    if (!input_method_composing()) {
        return;
    }
    QInputMethodEvent cancellation;
    process_input_method_event(&cancellation, true);
}

void ScintillaQuick_item::process_input_method_event(QInputMethodEvent* event, bool cancellation)
{
    // Copy & paste by johnsonj with a lot of helps of Neil
    // Great thanks for my forerunners, jiniya and BLUEnLIVE

    // IME composition mutates through m_core directly; batch the whole
    // event so property signals flush once composition is fully applied.
    const QPointer<ScintillaQuick_item> alive(this);
    const std::uint64_t binding_at_entry = m_native_binding_revision;
    Document* const original_document = m_core->pdoc;
    original_document->AddRef();
    const auto document_guard = qScopeGuard([original_document] { original_document->Release(); });
    begin_property_batch();
    const auto batch_guard = qScopeGuard([alive] {
        if (alive) {
            alive->end_property_batch();
        }
    });

    if (!cancellation && (m_core->pdoc->IsReadOnly() || m_core->SelectionContainsProtected())) {
        m_core->ShowCaretAtCurrentPosition();
        cursorChangedUpdateMarker();
        request_scene_graph_update(false, false, false);
        event->accept();
        return;
    }

    const auto event_guard = qScopeGuard([alive, event, binding_at_entry] {
        if (!alive || alive->m_native_binding_revision != binding_at_entry) {
            return;
        }
        alive->m_core->ShowCaretAtCurrentPosition();
        alive->cursorChangedUpdateMarker();
        if (!alive || alive->m_native_binding_revision != binding_at_entry) {
            return;
        }
        alive->syncQuickViewProperties();
        if (!alive || alive->m_native_binding_revision != binding_at_entry) {
            return;
        }
        alive->request_scene_graph_update(true, true, false);
        event->accept();
    });

    // A Selection from the preceding event belongs to surrounding text. A
    // changed preedit consumes it as a committed edit; an attribute-only
    // update of the same preedit leaves it in place.
    const bool consume_surrounding_selection =
        m_core->pdoc->TentativeActive() && m_ime_preserve_selection &&
        event->preeditString() != m_ime_preedit;
    m_ime_preedit.clear();

    const bool restore_selection = m_ime_restore_selection;
    const Sci::Position composition_caret = m_ime_caret;
    const Sci::Position composition_anchor = m_ime_anchor;
    std::unique_ptr<Ime_query_context> cancelled_context;
    if (cancellation) {
        // Retire old view state before rollback notifications can rebind the
        // item. Only the retained document and captured selection are restored.
        cancelled_context = std::move(m_ime_query_context);
        m_ime_restore_selection = false;
        m_ime_preserve_selection = false;
        m_preedit_pos = -1;
        m_core->view.imeCaretBlockOverride = false;
    }

    bool initial_compose = false;
    if (m_core->pdoc->TentativeActive()) {
        original_document->TentativeUndo(cancellation);
        if (!alive || m_native_binding_revision != binding_at_entry) {
            return;
        }
        if (restore_selection) {
            m_core->SetSelection(
                SelectionPosition(composition_caret),
                SelectionPosition(composition_anchor));
        }
        else
        if (cancelled_context) {
            cancelled_context->restore_native_selection(*m_core);
        }
        else
        if (m_ime_query_context) {
            // Inverse text edits can collapse adjacent carets. Recover the
            // complete native selection before the next event applies edits.
            m_ime_query_context->restore_native_selection(*m_core);
        }
    }
    else {
        // No tentative undo means start of this composition so
        // Fill in any virtual spaces.
        initial_compose = true;
    }

    m_ime_query_context.reset();
    m_preedit_pos = -1;
    m_core->view.imeCaretBlockOverride = false;

    const bool has_replacement = event->replacementStart() != 0 || event->replacementLength() != 0;
    const bool has_selection_deletion =
        !cancellation && consume_surrounding_selection && !m_core->sel.Empty() &&
        event->commitString().isEmpty() && !has_replacement;
    const bool apply_replacements = has_replacement || has_selection_deletion;
    if (!event->commitString().isEmpty() || apply_replacements) {
        const QString& commit_str = event->commitString();
        const int commit_str_len  = commit_str.length();

        m_ime_restore_selection = false;
        m_ime_preserve_selection = false;

        std::vector<ScintillaQuick_edit_replacement> replacements;
        if ((apply_replacements || edit_handler_active()) &&
            !ime_commit_replacements(*event, replacements))
        {
            dispatch_scintilla_message_raw(
                SCI_SETSTATUS,
                static_cast<uptr_t>(Status::Failure),
                0);
            return;
        }
        // A deletion changes surrounding text without moving composition to
        // the deletion site. Translate the origin through the ordered edits.
        Sci::Position deletion_origin = m_core->sel.RangeMain().Start().Position();
        if (commit_str.isEmpty()) {
            for (const ScintillaQuick_edit_replacement& replacement : replacements) {
                if (deletion_origin > replacement.position) {
                    deletion_origin -= std::min(
                        deletion_origin - replacement.position,
                        replacement.deleted_length);
                }
            }
        }
        const ScintillaQuick_edit_disposition disposition = edit_handler_active()
            ? dispatch_edit_span(replacements)
            : ScintillaQuick_edit_disposition::DECLINED;
        if (disposition == ScintillaQuick_edit_disposition::REJECTED) {
            return;
        }

        if (disposition == ScintillaQuick_edit_disposition::DECLINED) {
            UndoGroup undo(m_core->pdoc, apply_replacements);
            const bool was_overstrike = m_core->inOverstrike;
            const auto overstrike_guard = qScopeGuard([this, was_overstrike] {
                m_core->inOverstrike = was_overstrike;
            });
            if (apply_replacements) {
                // The replacement plan owns deletion; overtype must not remove
                // more surrounding text as the committed characters arrive.
                m_core->inOverstrike = false;
                for (const ScintillaQuick_edit_replacement& replacement : replacements) {
                    m_core->SetSelection(
                        SelectionPosition(replacement.position + replacement.deleted_length),
                        SelectionPosition(replacement.position));
                    m_core->ClearSelection();
                }
            }
            for (int i = 0; i < commit_str_len;) {
                const int         uc_width       = commit_str.at(i).isHighSurrogate() ? 2 : 1;
                const QStringView one_char_utf16 = QStringView(commit_str).mid(i, uc_width);
                const QByteArray  one_char       = m_core->BytesForDocument(one_char_utf16);

                m_core->InsertCharacter(
                    std::string_view(one_char.data(), one_char.length()), CharacterSource::DirectInput);
                i += uc_width;
            }
        }
        // A handled edit owns its final selection, including any mapping into
        // a rebuilt model projection. Raw offsets apply only to native edits.
        if (commit_str.isEmpty() && disposition == ScintillaQuick_edit_disposition::DECLINED)
        {
            m_core->SetEmptySelection(SelectionPosition(deletion_origin));
        }
        initial_compose = true;
    }

    // Selection attributes address committed surrounding text. Apply them
    // after the commit and before starting the next tentative composition.
    for (int i = 0; i < event->attributes().size(); ++i) {
        const QInputMethodEvent::Attribute& a = event->attributes().at(i);
        if (a.type == QInputMethodEvent::Selection) {
            // Qt reports the attribute range in UTF-16 code units relative
            // to the surrounding text (the caret paragraph); Scintilla
            // positions are UTF-8 byte offsets, so convert through the
            // document's UTF-16 helpers rather than adding bytes.
            const Sci::Position cur_pos = m_core->CurrentPosition();
            const Sci::Position para_start = m_core->pdoc->ParaUp(cur_pos);
            const Sci::Position para_end   = m_core->pdoc->ParaDown(cur_pos);
            const int para_length =
                bounded_ime_length(m_core->pdoc->CountUTF16(para_start, para_end));
            const int anchor_offset = clamped_ime_position(a.start, para_length);
            const int caret_offset = clamped_ime_position(
                static_cast<long long>(a.start) + a.length,
                para_length);
            const Sci::Position anchor = m_core->pdoc->GetRelativePositionUTF16(para_start, anchor_offset);
            const Sci::Position caret  = m_core->pdoc->GetRelativePositionUTF16(para_start, caret_offset);
            if (anchor < 0 || caret < 0) {
                dispatch_scintilla_message_raw(
                    SCI_SETSTATUS,
                    static_cast<uptr_t>(Status::Failure),
                    0);
                return;
            }
            m_core->SetSelection(SelectionPosition(caret), SelectionPosition(anchor));
            m_ime_restore_selection = false;
            m_ime_preserve_selection = true;

            // update markers by triggering QtAndroidInputContext::updateSelectionHandles()
            cursorChangedUpdateMarker();
        }
    }

    if (!event->preeditString().isEmpty()) {
        const QString preedit_str = event->preeditString();
        const int preedit_str_len = preedit_str.length();

        if (edit_handler_active() || m_ime_preserve_selection) {
            ScintillaQuick_edit_replacement replacement;
            if (!single_stream_replacement({}, replacement)) {
                dispatch_scintilla_message_raw(
                    SCI_SETSTATUS,
                    static_cast<uptr_t>(Status::Failure),
                    0);
                event->accept();
                return;
            }
            if (!m_ime_restore_selection) {
                const SelectionRange& selection = m_core->sel.RangeMain();
                m_ime_anchor = selection.anchor.Position();
                m_ime_caret  = selection.caret.Position();
                m_ime_restore_selection = true;
            }
            m_core->pdoc->TentativeStart();
            if (m_ime_preserve_selection) {
                // A Selection attribute addresses already committed text.
                // Preedit belongs at its caret; it must not replace that text.
                m_core->SetEmptySelection(SelectionPosition(m_ime_caret));
            }
            else {
                m_core->ClearBeforeTentativeStart();
            }
        }
        else {
            if (initial_compose) {
                m_core->ClearBeforeTentativeStart();
            }
            m_core->pdoc->TentativeStart(); // TentativeActive() from now on.
        }

        // Qt queries the committed paragraph and selection while Scintilla
        // renders preedit as tentative document edits. Capture that context
        // after the commit/selection removal and before any preedit mutation.
        m_ime_query_context = std::make_unique<Ime_query_context>(
            *m_core,
            m_ime_preserve_selection ? m_ime_caret : m_core->CurrentPosition(),
            m_ime_preserve_selection ? m_ime_anchor : m_core->sel.RangeMain().anchor.Position());

        std::vector<int> ime_indicator = MapImeIndicators(event);

        const bool was_overstrike = m_core->inOverstrike;
        const auto overstrike_guard = qScopeGuard([this, was_overstrike] {
            m_core->inOverstrike = was_overstrike;
        });
        if (m_ime_preserve_selection) {
            m_core->inOverstrike = false;
        }
        for (int i = 0; i < preedit_str_len;) {
            const int         uc_width       = preedit_str.at(i).isHighSurrogate() ? 2 : 1;
            const QStringView one_char_utf16 = QStringView(preedit_str).mid(i, uc_width);
            const QByteArray  one_char       = m_core->BytesForDocument(one_char_utf16);
            const int         one_char_len   = one_char.length();

            m_core->InsertCharacter(
                std::string_view(one_char.data(), one_char_len), CharacterSource::TentativeInput);

            DrawImeIndicator(ime_indicator[i], one_char_len);
            i += uc_width;
        }

        const Sci::Position preedit_end = m_core->CurrentPosition();
        m_ime_query_context->set_preedit_range(
            m_core->pdoc->GetRelativePositionUTF16(preedit_end, -preedit_str_len),
            preedit_end);

        // Move IME carets.
        int ime_caret_pos            = GetImeCaretPos(event, preedit_str_len);
        int ime_end_to_ime_caret_u16 = ime_caret_pos - preedit_str_len;
        const Sci::Position ime_caret_pos_doc =
            m_core->pdoc->GetRelativePositionUTF16(m_core->CurrentPosition(), ime_end_to_ime_caret_u16);

        MoveImeCarets(-m_core->CurrentPosition() + ime_caret_pos_doc);

        if (IsHangul(preedit_str.at(0))) {
#ifndef Q_OS_WIN
            if (ime_caret_pos > 0) {
                int one_char_before = m_core->pdoc->GetRelativePosition(m_core->CurrentPosition(), -1);
                MoveImeCarets(-m_core->CurrentPosition() + one_char_before);
            }
#endif
            m_core->view.imeCaretBlockOverride = true;
        }

        // Set candidate box position for Qt::ImMicroFocus.
        m_ime_preedit = preedit_str;
        m_preedit_pos = m_core->CurrentPosition();
        m_core->EnsureCaretVisible();
    }
    else {
        m_ime_restore_selection = false;
        m_ime_preserve_selection = false;
    }
}

QVariant ScintillaQuick_item::inputMethodQuery(Qt::InputMethodQuery property, QVariant argument) const
{
    if (property == Qt::ImCursorPosition && !argument.isNull()) {
        const QPointF pt = argument.toPointF();
        if (!pt.isNull()) {
            Point scintilla_point   = PointFromQPointF(pt);
            Sci::Position point_pos = m_core->PositionFromLocation(scintilla_point);
            if (const Ime_query_context* context = ime_query_context()) {
                return context->position_at(m_core->pdoc, point_pos);
            }
            const Sci::Position pos        = send(SCI_GETCURRENTPOS);
            const Sci::Position para_start = m_core->pdoc->ParaUp(pos);
            return QVariant(utf16_offset_from(m_core->pdoc, para_start, point_pos));
        }
        return inputMethodQuery(property);
    }

    return inputMethodQuery(property);
}

QVariant ScintillaQuick_item::inputMethodQuery(Qt::InputMethodQuery query) const
{
    const Ime_query_context* context = ime_query_context();
    if (context) {
        const QVariant value = context->query(query, m_core->pdoc);
        if (value.isValid()) {
            return value;
        }
    }
    const Scintilla::Position pos  = send(SCI_GETCURRENTPOS);
    const Scintilla::Position line = send(SCI_LINEFROMPOSITION, pos);

    switch (query) {
        case Qt::ImEnabled: {
            return QVariant((bool)(flags() & ItemAcceptsInputMethod));
        }
        case Qt::ImHints:
            return QVariant((int)inputMethodHints());
        case Qt::ImReadOnly:
            return QVariant(m_core->pdoc->IsReadOnly());
        case Qt::ImInputItemClipRectangle:
            return QQuickItem::inputMethodQuery(query);
        // see: QQuickTextControl::inputMethodQuery()
        case Qt::ImMaximumTextLength:
            return QVariant(); // No limit.
        case Qt::ImAnchorRectangle: {
            const SelectionPosition anchor = context && context->has_selection()
                ? SelectionPosition(context->anchor_position())
                : m_core->sel.RangeMain().anchor;
            const Point pt_anchor          = m_core->LocationFromPosition(anchor);

            const int width  = static_cast<int>(send(SCI_GETCARETWIDTH));
            const int height = static_cast<int>(
                send(SCI_TEXTHEIGHT, send(SCI_LINEFROMPOSITION, anchor.Position())));
            return QRect(pt_anchor.x, pt_anchor.y, width, height);
        }
        // selection == Position <--> AnchorPosition
        case Qt::ImAnchorPosition: {
            const SelectionPosition anchor = m_core->sel.RangeMain().anchor;

            const Sci::Position para_start = m_core->pdoc->ParaUp(pos);
            return utf16_offset_from(m_core->pdoc, para_start, anchor.Position());
        }
        case Qt::ImAbsolutePosition: {
            return QVariant(bounded_ime_length(m_core->pdoc->CountUTF16(0, pos)));
        }
        case Qt::ImTextAfterCursor: {
            return ime_text_in_range(m_core->pdoc, pos, m_core->pdoc->ParaDown(pos));
        }
        case Qt::ImTextBeforeCursor: {
            return ime_text_in_range(m_core->pdoc, m_core->pdoc->ParaUp(pos), pos);
        }
        case Qt::ImCursorRectangle: {
            const Scintilla::Position start_pos = (m_preedit_pos >= 0) ? m_preedit_pos : pos;
            const Point pt   = m_core->LocationFromPosition(start_pos);
            const int width  = static_cast<int>(send(SCI_GETCARETWIDTH));
            const int height = static_cast<int>(send(SCI_TEXTHEIGHT, line));
            return QRectF(pt.x, pt.y, width, height).toRect();
        }

        case Qt::ImFont: {
            const sptr_t style = send(SCI_GETSTYLEAT, pos);
            m_core->RefreshStyleData();
            const Style& caret_style = m_core->vs.styles[style];
            QFont font = realized_font(caret_style.font.get());
            font.setUnderline(caret_style.underline);
            return font;
        }

        case Qt::ImCursorPosition: {
            const Scintilla::Position para_start = m_core->pdoc->ParaUp(pos);
            return QVariant(utf16_offset_from(m_core->pdoc, para_start, pos));
        }

        case Qt::ImSurroundingText: {
            const Scintilla::Position para_start = m_core->pdoc->ParaUp(pos);
            const Scintilla::Position para_end   = m_core->pdoc->ParaDown(pos);
            return ime_text_in_range(m_core->pdoc, para_start, para_end);
        }

        case Qt::ImCurrentSelection: {
            // Read the main selection straight from the document with an
            // explicit byte length: SCI_GETSELTEXT routes through
            // SelectionText, which replaces embedded NUL bytes with spaces
            // for clipboard safety, and a NUL-terminated conversion would
            // truncate at the first NUL.
            const SelectionRange& range = m_core->sel.RangeMain();
            return ime_text_in_range(m_core->pdoc, range.Start().Position(), range.End().Position());
        }

        default:
            return QVariant();
    }
}

void ScintillaQuick_item::touchEvent(QTouchEvent * event)
{
    if (m_core->pdoc->IsReadOnly()) {
        return;
    }

    forceActiveFocus();

    if (event->touchPointStates() == Qt::TouchPointPressed && event->points().count() > 0) {
        m_last_touch_press_time = m_elapsed_timer.elapsed();
        cursorChangedUpdateMarker();
    }
    else
    if (event->touchPointStates() == Qt::TouchPointReleased && event->points().count() > 0) {
        // is ths a short touch (m_elapsed_timer between press and release < 100ms) ?
        if (m_last_touch_press_time >= 0 && (m_elapsed_timer.elapsed() - m_last_touch_press_time) < 100) {
            QTouchEvent::TouchPoint point = event->points().first();
            QPoint mouse_pressed_point = point.position().toPoint();
            Point scintilla_point      = PointFromQPoint(mouse_pressed_point);

            Sci::Position pos = m_core->PositionFromLocation(scintilla_point);
            m_core->MovePositionTo(pos);

#ifdef Q_OS_ANDROID
            // Android: trigger software keyboard for inputs:
            // https://stackoverflow.com/questions/39436518/how-to-get-the-android-keyboard-to-appear-when-using-qt-for-android
            // https://stackoverflow.com/questions/5724811/how-to-show-the-keyboard-on-qt

            // Check if not in readonly modus --> pdoc->IsReadOnly()
            if (hasActiveFocus() && !m_core->pdoc->IsReadOnly()) {
                QInputMethod* keyboard = qGuiApp->inputMethod();
                if (!keyboard->isVisible()) {
                    keyboard->show();
                }
            }
#endif

            cursorChangedUpdateMarker();
        }
    }
    else {
        QQuickItem::touchEvent(event);
        return;
    }

    event->accept();
}

std::optional<ScintillaQuick_item::text_margin_row_t> ScintillaQuick_item::text_margin_row_at(
    const QPointF& point) const
{
    if (point.x() < 0 || point.y() < 0 || point.x() >= width() || point.y() >= height()) {
        return std::nullopt;
    }
    const auto& view_style = m_core->vs;
    qreal left = 0;
    for (size_t margin = 0; margin < view_style.ms.size(); ++margin) {
        const auto& column = view_style.ms[margin];
        const qreal right = left + column.width;
        if (point.x() >= left && point.x() < right &&
            (column.style == MarginType::Text || column.style == MarginType::RText))
        {
            const auto origin = m_core->GetVisibleOriginInMain();
            const Sci::Line display = m_core->TopLineOfMain() +
                static_cast<Sci::Line>(std::floor((point.y() + origin.y) / view_style.lineHeight));
            if (display < 0 || display >= m_core->pcs->LinesDisplayed()) {
                return std::nullopt;
            }
            const Sci::Line line = m_core->pcs->DocFromDisplay(display);
            const int subline = static_cast<int>(display - m_core->pcs->DisplayFromDoc(line));
            const int annotation_lines = view_style.annotationVisible == AnnotationVisible::Hidden
                ? 0 : m_core->pdoc->AnnotationLines(line);
            if (subline >= m_core->pcs->GetHeight(line) - annotation_lines) {
                return std::nullopt;
            }
            return text_margin_row_t{
                static_cast<int>(margin), static_cast<int>(line), subline,
                display == std::max<Sci::Line>(0, m_core->TopLineOfMain())};
        }
        left = right;
    }
    return std::nullopt;
}

void ScintillaQuick_item::update_margin_text_cursor(const QPointF& point, bool actionable)
{
    const auto cursor = actionable ? Window::Cursor::hand
        : point.x() < m_core->vs.fixedColumnWidth
            ? m_core->GetMarginCursor(Point(point.x(), point.y()))
            : Window::Cursor::text;
    m_core->wMain.SetCursor(cursor);
}

void ScintillaQuick_item::updatePolish()
{
    if (m_properties_sync_pending) {
        syncQuickViewProperties();
    }
    if (m_render_data) {
        m_render_data->update_pending = false;
    }
    if (m_render_data && m_render_data->snapshot_dirty) {
        build_render_snapshot();
    }
}

QSGNode* ScintillaQuick_item::updatePaintNode(QSGNode * old_node, UpdatePaintNodeData * update_paint_node_data)
{
    Q_UNUSED(update_paint_node_data);

    if (!m_render_data) {
        delete old_node;
        return nullptr;
    }

    return m_render_data->renderer.update(window(), old_node, m_render_data->snapshot, m_render_data->frame);
}

void ScintillaQuick_item::build_render_snapshot()
{
    if (!m_render_data) {
        return;
    }
    m_core->process_idle_work();

    if (!m_render_data->static_content_dirty && !m_render_data->overlay_content_dirty &&
        m_render_data->caret_capture_valid)
    {
        const int caret_width = static_cast<int>(send(SCI_GETCARETWIDTH));
        if (hasActiveFocus() && m_core && m_core->caret.active && m_core->caret.on && caret_width > 0) {
            m_render_data->frame.caret_primitives = m_render_data->captured_caret_primitives;
        }
        else {
            m_render_data->frame.caret_primitives.clear();
        }
        m_render_data->snapshot_dirty = false;
        m_core->NotifyPainted();
        return;
    }

    const int current_first_visible_line = m_core ? static_cast<int>(send(SCI_GETFIRSTVISIBLELINE)) : -1;
    const int current_x_offset           = m_core ? static_cast<int>(send(SCI_GETXOFFSET))          : -1;
    const int previous_scroll_width      = m_core ? static_cast<int>(send(SCI_GETSCROLLWIDTH))      :  0;
    const bool scroll_position_changed =
        m_render_data->previous_first_visible_line < 0                           ||
        m_render_data->previous_x_offset           < 0                           ||
        current_first_visible_line != m_render_data->previous_first_visible_line ||
        current_x_offset           != m_render_data->previous_x_offset;
    Render_frame frame;
    const bool static_content_dirty =
        scroll_position_changed || m_render_data->static_content_dirty;
    const bool overlay_only_capture = !static_content_dirty && m_render_data->overlay_content_dirty;

    Render_snapshot snapshot;
    if (!static_content_dirty) {
        snapshot = m_render_data->snapshot;
    }
    else {
        snapshot.static_revision = m_render_data->snapshot.static_revision + 1;
        snapshot.item_size  = QSizeF(width(), height());
        snapshot.background = QColorFromColourRGBA(m_core->vs.styles[StyleDefault].back);
        snapshot.gutter_bands.reserve(k_margin_count);
        qreal margin_left = 0.0;
        for (int margin = 0; margin < k_margin_count; ++margin) {
            const int margin_width = static_cast<int>(send(SCI_GETMARGINWIDTHN, margin));
            if (margin_width <= 0) {
                continue;
            }

            snapshot.gutter_bands.push_back(margin_background_for(
                m_core->vs, margin,
                QRectF(margin_left, 0.0, static_cast<qreal>(margin_width), height()),
                static_cast<int>(m_core->GetVisibleOriginInMain().y) & 1));
            margin_left += margin_width;
        }
    }

    if (overlay_only_capture && m_core) {
        frame = m_core->current_render_frame(false, false, false);
    }
    else
    if (m_core) {
        frame = m_core->current_render_frame(
            static_content_dirty,
            m_render_data->style_sync_needed && static_content_dirty,
            m_render_data->scrolling_update);
    }

    if (!static_content_dirty) {
        frame.text_rect   = m_render_data->frame.text_rect;
        frame.margin_rect = m_render_data->frame.margin_rect;
        frame.visual_lines           = std::move(m_render_data->frame.visual_lines);
        frame.indicator_primitives   = std::move(m_render_data->frame.indicator_primitives);
        frame.marker_primitives      = std::move(m_render_data->frame.marker_primitives);
        frame.margin_text_primitives = std::move(m_render_data->frame.margin_text_primitives);
        frame.fold_display_texts     = std::move(m_render_data->frame.fold_display_texts);
        frame.eol_annotations        = std::move(m_render_data->frame.eol_annotations);
        frame.annotations            = std::move(m_render_data->frame.annotations);
        frame.whitespace_marks       = std::move(m_render_data->frame.whitespace_marks);
        frame.decoration_underlines  = std::move(m_render_data->frame.decoration_underlines);
        frame.indent_guides          = std::move(m_render_data->frame.indent_guides);
    }

    m_render_data->captured_caret_primitives = frame.caret_primitives;
    m_render_data->caret_capture_valid = true;

    const int caret_width = static_cast<int>(send(SCI_GETCARETWIDTH));
    if (!(hasActiveFocus() && m_core && m_core->caret.active && m_core->caret.on && caret_width > 0)) {
        frame.caret_primitives.clear();
    }

    m_render_data->snapshot                            = std::move(snapshot);
    m_render_data->frame                               = std::move(frame);
    m_render_data->snapshot_dirty                      = false;
    m_render_data->static_content_dirty                = false;
    m_render_data->style_sync_needed                   = false;
    m_render_data->scrolling_update                    = false;
    m_render_data->overlay_content_dirty               = false;
    m_render_data->previous_first_visible_line = current_first_visible_line;
    m_render_data->previous_x_offset           = m_core ? m_core->xOffset : current_x_offset;

    if (m_core) {
        const int current_scroll_width = static_cast<int>(send(SCI_GETSCROLLWIDTH));
        if (current_scroll_width != previous_scroll_width) {
            syncQuickViewProperties();
        }
        m_core->NotifyPainted();
    }
}

std::vector<Displayed_row_for_test> ScintillaQuick_item::displayed_rows_for_test() const
{
    if (!m_render_data) {
        return {};
    }

    std::vector<Displayed_row_for_test> rows;
    rows.reserve(m_render_data->frame.visual_lines.size());
    for (const Visual_line_frame& line : m_render_data->frame.visual_lines) {
        Displayed_row_for_test row;
        row.document_line = line.key.document_line;
        row.subline_index = line.key.subline_index;
        row.top           = line.clip_rect.top();
        row.bottom        = line.clip_rect.bottom();
        row.text          = text_for_visual_line(line);
        rows.push_back(std::move(row));
    }
    return rows;
}

const Render_frame& ScintillaQuick_item::rendered_frame_for_test() const
{
    static const Render_frame empty_frame;
    return m_render_data ? m_render_data->frame : empty_frame;
}

std::shared_ptr<ScintillaQuick_item::Save_fence> ScintillaQuick_item::capture_save_fence()
{
    std::erase_if(m_save_fences, [](const auto& fence) { return fence.expired(); });
    auto fence = std::make_shared<Save_fence>(m_native_binding_revision, m_mutation_generation);
    m_save_fences.push_back(fence);
    return fence;
}

void ScintillaQuick_item::invalidate_save_fences()
{
    std::erase_if(m_save_fences, [](const auto& weak) {
        if (const auto fence = weak.lock()) {
            fence->invalidate();
        }
        return true;
    });
}

struct ScintillaQuick_item::Save_point_acknowledgement
{
    struct Recipient
    {
        QPointer<ScintillaQuick_item> item;
        std::shared_ptr<Save_fence> fence;
        NotificationData notification;
    };

    Document* document = nullptr;
    QPointer<ScintillaQuick_item> owner;
    std::shared_ptr<Save_fence> source;
    std::vector<Recipient> recipients;
    std::function<void(bool)> completed;
};

ScintillaQuick_item::Save_point_acknowledgement*&
ScintillaQuick_item::save_point_acknowledgement_slot() noexcept
{
    static thread_local Save_point_acknowledgement* acknowledgement = nullptr;
    return acknowledgement;
}

bool ScintillaQuick_item::defer_save_point(NotificationData notification)
{
    auto* acknowledgement = save_point_acknowledgement_slot();
    if (!acknowledgement || notification.nmhdr.code != Notification::SavePointReached ||
        acknowledgement->document != m_core->pdoc)
    {
        return false;
    }
    // Collect the actual Document watchers, including native aliases which
    // are not registered framework views. This custody ends with this Save.
    acknowledgement->recipients.push_back({this, capture_save_fence(), notification});
    return true;
}

void ScintillaQuick_item::acknowledge_save_point(
    std::shared_ptr<Save_fence> fence, std::function<void(bool)> completed)
{
    if (!fence || !fence->is_current() || fence->binding_revision != m_native_binding_revision ||
        fence->content_revision != m_mutation_generation)
    {
        completed(false);
        return;
    }
    auto acknowledgement = std::make_shared<Save_point_acknowledgement>();
    acknowledgement->document = m_core->pdoc;
    acknowledgement->owner = this;
    acknowledgement->source = std::move(fence);
    acknowledgement->completed = std::move(completed);
    {
        auto* previous = std::exchange(save_point_acknowledgement_slot(), acknowledgement.get());
        const auto restore = qScopeGuard([previous] { save_point_acknowledgement_slot() = previous; });
        send(SCI_SETSAVEPOINT, 0, 0);
    }
    publish_save_point_acknowledgement(std::move(acknowledgement));
}

void ScintillaQuick_item::publish_save_point_acknowledgement(
    std::shared_ptr<Save_point_acknowledgement> acknowledgement)
{
    const auto frames_active = [](const QPointer<ScintillaQuick_item>& item) {
        return item && (item->m_core->m_wnd_proc_depth != 0 ||
            !item->m_core->m_direct_status_captures.empty() ||
            item->m_property_batch_depth != 0 || item->m_property_publication_depth != 0);
    };
    // Completion can arrive through a nested event loop in another alias's
    // native callback. A queued turn alone does not prove those frames left.
    if (frames_active(acknowledgement->owner) ||
        std::ranges::any_of(acknowledgement->recipients,
            [&](const auto& recipient) { return frames_active(recipient.item); }))
    {
        QTimer::singleShot(0, QCoreApplication::instance(), [acknowledgement = std::move(acknowledgement)] {
            publish_save_point_acknowledgement(acknowledgement);
        });
        return;
    }
    for (const auto& recipient : acknowledgement->recipients) {
        if (!acknowledgement->source->is_current()) {
            break;
        }
        if (recipient.item && recipient.fence->is_current()) {
            recipient.item->publish_save_point(recipient.notification, acknowledgement->source, recipient.fence);
        }
    }
    acknowledgement->completed(acknowledgement->source->is_current());
}

void ScintillaQuick_item::publish_save_point(NotificationData notification,
    const std::shared_ptr<Save_fence>& source, const std::shared_ptr<Save_fence>& recipient)
{
    const QPointer<ScintillaQuick_item> alive(this);
    const auto current = [&] { return alive && source->is_current() && recipient->is_current(); };
    static const QMetaMethod typed_signal = QMetaMethod::fromSignal(&ScintillaQuick_item::notificationReceived);
    const bool typed_connected = isSignalConnected(typed_signal);
    const auto payload = notification_text_payload(notification);
    const auto snapshot = typed_connected ? notification_snapshot_from(notification, payload)
                                          : ScintillaQuick_notification();
    if (!current()) {
        return;
    }
    if (typed_connected) {
        emit notificationReceived(snapshot);
        if (!current()) {
            return;
        }
    }
    // Do not replay a clean notification after an earlier signal or watcher
    // invalidated the captured document.
    if (notification.nmhdr.code == Notification::SavePointReached) {
        emit savePointChanged(false);
    }
    else if (notification.nmhdr.code == Notification::SavePointLeft) {
        emit savePointChanged(true);
    }
}

void ScintillaQuick_item::capture_ime_deletion(Scintilla::Position position, Scintilla::Position length)
{
    if (ime_query_context()) {
        m_ime_query_context->capture_deletion(position, length);
    }
}

void ScintillaQuick_item::record_actual_text_mutation(
    Scintilla::Position position, std::string_view text, bool insertion, bool lines_changed)
{
    // Called from ScintillaQuick_core::NotifyModified() for an observed
    // InsertText/DeleteText, before any public notification filtering.
    invalidate_save_fences();
    if (m_ime_query_context) {
        if (m_ime_query_context->matches(m_core->pdoc)) {
            m_ime_query_context->record_mutation(position, text, insertion);
        }
        else {
            m_ime_query_context.reset();
        }
    }
    ++m_mutation_generation;
    if (lines_changed) {
        ++m_native_line_revision;
    }
    m_last_find_start = -1;
    m_last_find_end   = -1;
    m_last_find_text.clear();
    m_text_dirty = true;
    if (m_property_batch_depth == 0) {
        // The mutation reached Scintilla outside any send()/operation batch
        // (a code path that drives m_core directly without going through
        // event()); flush immediately rather than losing the signal.
        flush_property_changes();
    }
}

ScintillaQuick_item::Marker_line_scan ScintillaQuick_item::scan_exclusive_marker_lines(
    int marker_number, int first_line, int last_line, int max_lines, int max_results) const
{
    Marker_line_scan result;
    if (!m_core || !m_core->pdoc || marker_number < 0 || marker_number > 31 ||
        first_line < 0 || max_lines <= 0 || max_results <= 0)
    {
        return result;
    }
    const auto count = m_core->pdoc->LinesTotal();
    if (first_line >= count || last_line < 0) {
        return result;
    }
    const int direction = first_line <= last_line ? 1 : -1;
    const auto end = std::min<Scintilla::Line>(last_line, count - 1);
    auto line = Scintilla::Line(first_line);
    const auto in_range = [&] { return direction > 0 ? line <= end : line >= end; };
    for (int inspected = 0; in_range() && inspected < std::min(max_lines, 4096) &&
         result.lines.size() < std::min(max_results, 4096); ++inspected, line += direction)
    {
        ++result.scanned_lines;
        if (m_core->pdoc->MarkerNumberFromLine(line, 0) == marker_number) {
            result.lines.append(int(line));
        }
    }
    if (in_range()) {
        result.next_line = int(line);
    }
    return result;
}

void ScintillaQuick_item::begin_property_batch() const
{
    ++m_property_batch_depth;
}

void ScintillaQuick_item::end_property_batch() const
{
    if (--m_property_batch_depth == 0) {
        flush_property_changes();
    }
}

void ScintillaQuick_item::flush_property_changes() const
{
    // Snapshot and clear all state before emitting anything: a slot may
    // re-enter the editor or delete it, and nothing below may depend on
    // member state surviving an emission.
    const bool text_changed     = std::exchange(m_text_dirty, false);
    const bool readonly_changed = std::exchange(m_readonly_dirty, false);
    if (!text_changed && !readonly_changed) {
        return;
    }

    ScintillaQuick_item* self = const_cast<ScintillaQuick_item*>(this);

    const QPointer<ScintillaQuick_item> alive(self);
    ++m_property_publication_depth;
    const auto leave_publication = qScopeGuard([alive] {
        if (alive) { --alive->m_property_publication_depth; }
    });

    // Refresh the input method before the notification so that observers of
    // readonlyChanged() already see the final state.
    if (readonly_changed) {
        self->updateInputMethod(Qt::ImReadOnly);
    }

    if (alive && text_changed) {
        emit self->textChanged();
    }
    if (alive && readonly_changed) {
        emit self->readonlyChanged();
    }
}

void ScintillaQuick_item::notifyParent(NotificationData scn)
{
    static const QMetaMethod notification_received_signal =
        QMetaMethod::fromSignal(&ScintillaQuick_item::notificationReceived);
    const bool safe_notification_connected = isSignalConnected(notification_received_signal);

    // Own the payload before a synchronous receiver can re-enter Scintilla
    // and invalidate the original buffer. Each nested delivery owns its copy.
    const notification_text_t notification_text = notification_text_payload(scn);
    const QByteArray& delivered_text            = notification_text.bytes;

    const ScintillaQuick_notification snapshot = safe_notification_connected
        ? notification_snapshot_from(scn, notification_text)
        : ScintillaQuick_notification();

    if (safe_notification_connected) {
        emit notificationReceived(snapshot);
    }

    switch (scn.nmhdr.code) {
        case Notification::StyleNeeded:
            emit styleNeeded(scn.position);
            request_scene_graph_update(true, true, false);
            break;

        case Notification::CharAdded:        emit charAdded(scn.ch);       break;
        case Notification::SavePointReached: emit savePointChanged(false); break;
        case Notification::SavePointLeft:    emit savePointChanged(true);  break;
        case Notification::ModifyAttemptRO:  emit modifyAttemptReadOnly(); break;
        case Notification::Key:              emit key(scn.ch);             break;

        case Notification::DoubleClick:
            emit doubleClick(scn.position, scn.line);
            break;

        case Notification::UpdateUI:
            updateQuickView(scn.updated);
            emit updateUi(scn.updated);
            break;

        case Notification::Modified: {
            const bool added = FlagSet(scn.modificationType, ModificationFlags::InsertText);
            const bool deleted = FlagSet(scn.modificationType, ModificationFlags::DeleteText);

            const Scintilla::Position length = send(SCI_GETTEXTLENGTH);
            bool first_line_added = (added && length == 1) || (deleted && length == 0);

            if (scn.linesAdded != 0) {
                emit linesAdded(scn.linesAdded);
            }
            else
            if (first_line_added) {
                emit linesAdded(added ? 1 : -1);
            }

            emit modified(scn.modificationType, scn.position, scn.length,
                scn.linesAdded, delivered_text, scn.line, scn.foldLevelNow, scn.foldLevelPrev);
            if (deleted) {
                reset_tracked_scroll_width();
            }
            request_scene_graph_update(true, true, false);
            // `textChanged()` is not derived from this public notification:
            // SCI_SETMODEVENTMASK can suppress it. Actual mutations are observed through
            // ScintillaQuick_core::NotifyModified() instead.
            break;
        }

        case Notification::MacroRecord:
            emit macroRecord(scn.message, scn.wParam, scn.lParam);
            break;

        case Notification::MarginClick:
            emit marginClicked(scn.position, scn.modifiers, scn.margin);
            break;

        case Notification::NeedShown:
            emit needShown(scn.position, scn.length);
            break;

        case Notification::Painted:
            emit painted();
            break;

        case Notification::UserListSelection:
            emit userListSelection();
            break;

        case Notification::URIDropped:
            emit uriDropped(QString::fromUtf8(delivered_text));
            break;

        case Notification::DwellStart:
            emit dwellStart(scn.x, scn.y);
            break;

        case Notification::DwellEnd:
            emit dwellEnd(scn.x, scn.y);
            break;

        case Notification::Zoom:
            reset_tracked_scroll_width();
            syncQuickViewProperties();
            request_scene_graph_update(true, true, false);
            emit zoom(send(SCI_GETZOOM));
            break;

        case Notification::HotSpotClick:
            emit hotSpotClick(scn.position, scn.modifiers);
            break;

        case Notification::HotSpotDoubleClick:
            emit hotSpotDoubleClick(scn.position, scn.modifiers);
            break;

        case Notification::CallTipClick:
            emit callTipClick();
            break;

        case Notification::AutoCSelection:
            emit autoCompleteSelection(scn.lParam, scintillaquick::decode_utf8_body(delivered_text));
            break;

        case Notification::AutoCCancelled:
            emit autoCompleteCancelled();
            break;

        case Notification::FocusIn:
            emit focusChanged(true);
            break;

        case Notification::FocusOut:
            emit focusChanged(false);
            break;

        default:
            return;
    }
}

KeyMod ScintillaQuick_item::ModifiersOfKeyboard()
{
    const bool shift = QGuiApplication::keyboardModifiers() & Qt::ShiftModifier;
    const bool ctrl  = QGuiApplication::keyboardModifiers() & Qt::ControlModifier;
    const bool alt   = QGuiApplication::keyboardModifiers() & Qt::AltModifier;

    return ModifierFlags(shift, ctrl, alt);
}

KeyMod ScintillaQuick_item::ModifiersOfMouse() const
{
    const auto kbd_modifiers = QGuiApplication::keyboardModifiers();
    const bool shift = kbd_modifiers & Qt::ShiftModifier;
    const bool ctrl  = kbd_modifiers & Qt::ControlModifier;
#if !defined(Q_OS_MAC) && !defined(Q_OS_WIN)
    // On X allow choice of rectangular modifier since most window
    // managers grab alt + click for moving windows.
    const bool alt = kbd_modifiers & modifierTranslated(m_core->m_rectangular_selection_modifier);
#else
    const bool alt = kbd_modifiers & Qt::AltModifier;
#endif
    return ModifierFlags(shift, ctrl, alt);
}

QString ScintillaQuick_item::getText() const
{
    const int text_length = static_cast<int>(send(SCI_GETTEXTLENGTH));
    QByteArray buffer(text_length + 1, Qt::Uninitialized);
    send(SCI_GETTEXT, text_length + 1, reinterpret_cast<sptr_t>(buffer.data()));
    return scintillaquick::decode_utf8_body(QByteArrayView(buffer.constData(), text_length));
}

void ScintillaQuick_item::setText(const QString& txt)
{
    set_text(txt, true, true);
}

void ScintillaQuick_item::set_text_deferred_styling(const QString& text)
{
    set_text(text, false, true);
}

void ScintillaQuick_item::set_text(const QString& text, bool colourise, bool take_focus)
{
    // The batch keeps textChanged() coalesced until the complete setter has
    // finished, so observers never see the intermediate state between
    // SCI_SETTEXT and the undo/colourise/focus/property post-actions.
    with_property_batch([&] {
        const QByteArray utf8 = text.toUtf8();
        const Edit_dispatch_outcome outcome =
            send_with_outcome(SCI_SETTEXT, 0, reinterpret_cast<sptr_t>(utf8.constData()));
        // Run the success side effects only when the local document actually
        // changed; a rejected edit, a handler that claimed the edit without
        // an apply callback, and a native no-op (for example against a
        // readonly document) must not clear undo history or report a change.
        if (outcome.disposition == ScintillaQuick_edit_disposition::REJECTED ||
            !outcome.local_document_changed)
        {
            return;
        }
        send(SCI_EMPTYUNDOBUFFER);
        if (colourise) {
            send(SCI_COLOURISE, 0, -1);
        }
        if (take_focus) {
            setFocus(true);
        }
        syncQuickViewProperties();
    });
    // `textChanged()` flushes when the batch above closes.
}

void ScintillaQuick_item::setFont(const QFont& newFont)
{
    // Intentionally scoped to this editor item only - we deliberately
    // do NOT touch QGuiApplication::setFont(), because the editor
    // font should not bleed into unrelated Quick items in the same
    // application.
    if (newFont == m_font) {
        return;
    }

    m_font = newFont;

    // Set the font for a style.
    setStylesFont(newFont, 0);
    syncQuickViewProperties();
    emit fontChanged();
    request_scene_graph_update(true, true, false);
}

int ScintillaQuick_item::getLogicalWidth() const
{
    return static_cast<int>(send(SCI_GETSCROLLWIDTH));
}

int ScintillaQuick_item::getLogicalHeight() const
{
    return getTotalLines() * getCharHeight();
}

int ScintillaQuick_item::getCharHeight() const
{
    return static_cast<int>(send(SCI_TEXTHEIGHT));
}

int ScintillaQuick_item::getCharWidth() const
{
    const char buf[] = "X";
    return static_cast<int>(send(SCI_TEXTWIDTH, 0, reinterpret_cast<sptr_t>(buf)));
}

int ScintillaQuick_item::getFirstVisibleLine() const
{
    return static_cast<int>(send(SCI_GETFIRSTVISIBLELINE));
}

void ScintillaQuick_item::setFirstVisibleLine(int line_no)
{
    send(SCI_SETFIRSTVISIBLELINE, line_no);
    syncQuickViewProperties();
}

int ScintillaQuick_item::getTotalLines() const
{
    return static_cast<int>(send(SCI_GETLINECOUNT));
}

int ScintillaQuick_item::getFirstVisibleColumn() const
{
    const int char_width = getCharWidth();
    if (char_width <= 0) {
        return 0;
    }
    return static_cast<int>(send(SCI_GETXOFFSET)) / char_width;
}

int ScintillaQuick_item::getTotalColumns() const
{
    const int char_width = getCharWidth();
    if (char_width <= 0) {
        return 0;
    }
    return static_cast<int>(send(SCI_GETSCROLLWIDTH)) / char_width;
}

int ScintillaQuick_item::getVisibleLines() const
{
    return static_cast<int>(send(SCI_LINESONSCREEN));
}

int ScintillaQuick_item::getVisibleColumns() const
{
    const int char_width = getCharWidth();
    if (char_width <= 0) {
        return 0;
    }

    const PRectangle text_rect = m_core->GetTextRectangle();
    const int visible_width    = std::max(0, static_cast<int>(text_rect.Width()));
    return visible_width / char_width;
}

Qt::InputMethodHints ScintillaQuick_item::inputMethodHints() const
{
    return m_input_method_hints | Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText | Qt::ImhMultiLine;
}

void ScintillaQuick_item::setInputMethodHints(Qt::InputMethodHints hints)
{
    if (hints == m_input_method_hints) {
        return;
    }

    m_input_method_hints = hints;
    updateInputMethod(Qt::ImHints);
    emit inputMethodHintsChanged();
}

bool ScintillaQuick_item::getReadonly() const
{
    bool flag = (bool)send(SCI_GETREADONLY);
    return flag;
}

void ScintillaQuick_item::setReadonly(bool value)
{
    if (value != getReadonly()) {
        // The batch flushes readonlyChanged() only after the setter has
        // finished; flush_property_changes() refreshes the input method
        // before emitting.
        with_property_batch([&] {
            send(SCI_SETREADONLY, value);
            syncQuickViewProperties();
        });
    }
}

void ScintillaQuick_item::updateQuickView(Update updated)
{
    const bool needs_property_sync =
        FlagSet(updated, Update::Content) ||
        FlagSet(updated, Update::VScroll) ||
        FlagSet(updated, Update::HScroll);
    if (needs_property_sync) {
        request_property_sync();
    }

    cursorChangedUpdateMarker();
    request_scene_graph_update(
        FlagSet(updated, Update::Content) || FlagSet(updated, Update::VScroll) || FlagSet(updated, Update::HScroll),
        FlagSet(updated, Update::Content) || FlagSet(updated, Update::VScroll),
        FlagSet(updated, Update::VScroll));
}

void ScintillaQuick_item::request_property_sync()
{
    if (m_properties_sync_pending) {
        return;
    }
    m_properties_sync_pending = true;
    if (m_in_sync_quick_view_properties) {
        return;
    }
    // Hidden editors and shared document buffers may never receive polish.
    QTimer::singleShot(0, this, [this] {
        if (m_properties_sync_pending) {
            syncQuickViewProperties();
        }
    });
}

void ScintillaQuick_item::syncQuickViewProperties()
{
    if (!m_core) {
        return;
    }

    // A property observer may call a setter that requires immediate sync.
    // Finish the current notification batch, then observe that new state.
    if (m_in_sync_quick_view_properties) {
        request_property_sync();
        return;
    }
    m_properties_sync_pending = false;
    m_in_sync_quick_view_properties = true;
    const auto sync_guard = qScopeGuard([this] {
        m_in_sync_quick_view_properties = false;
        if (m_properties_sync_pending) {
            m_properties_sync_pending = false;
            request_property_sync();
        }
    });

    update_auto_line_number_margin();

    const int char_height          = getCharHeight();
    const int char_width           = getCharWidth();
    const int line_count           = send(SCI_GETLINECOUNT);
    const int text_width           = send(SCI_GETSCROLLWIDTH);
    const int text_height          = line_count * char_height;
    const int total_columns        = (char_width > 0) ? (text_width / char_width) : 0;
    const int visible_lines        = send(SCI_LINESONSCREEN);
    const int visible_width        = std::max(0, static_cast<int>(m_core->GetTextRectangle().Width()));
    const int visible_columns      = (char_width > 0) ? visible_width / char_width : 0;
    const int first_visible_line   = send(SCI_GETFIRSTVISIBLELINE);
    const int first_visible_column = (char_width > 0) ? send(SCI_GETXOFFSET) / char_width : 0;

    set_vertical_scroll_state(m_vertical_scroll_max, m_vertical_scroll_page, first_visible_line);
    set_horizontal_scroll_state(m_horizontal_scroll_max, m_horizontal_scroll_page,
        static_cast<int>(send(SCI_GETXOFFSET)));

    using Item = ScintillaQuick_item;
    auto emit_if_changed = [this](int& cached_value, int current_value, void (Item::*signal)()) {
        if (cached_value != current_value) {
            cached_value = current_value;
            (this->*signal)();
        }
    };

    emit_if_changed(m_last_emitted_char_height,          char_height,          &Item::charHeightChanged);
    emit_if_changed(m_last_emitted_char_width,           char_width,           &Item::charWidthChanged);
    emit_if_changed(m_last_emitted_total_lines,          line_count,           &Item::totalLinesChanged);
    emit_if_changed(m_last_emitted_total_columns,        total_columns,        &Item::totalColumnsChanged);
    emit_if_changed(m_last_emitted_visible_lines,        visible_lines,        &Item::visibleLinesChanged);
    emit_if_changed(m_last_emitted_visible_columns,      visible_columns,      &Item::visibleColumnsChanged);
    emit_if_changed(m_last_emitted_first_visible_line,   first_visible_line,   &Item::firstVisibleLineChanged);
    emit_if_changed(m_last_emitted_first_visible_column, first_visible_column, &Item::firstVisibleColumnChanged);

    if (m_logical_width != text_width) {
        m_logical_width = text_width;
        emit logicalWidthChanged();
    }
    if (m_logical_height != text_height) {
        m_logical_height = text_height;
        emit logicalHeightChanged();
    }
}

void ScintillaQuick_item::set_vertical_scroll_state(int maximum, int page, int value)
{
    maximum = std::max(0, maximum);
    page    = std::max(0, page);
    value   = std::clamp(value, 0, maximum);
    const bool maximum_changed = m_vertical_scroll_max != maximum;
    const bool page_changed    = m_vertical_scroll_page != page;
    const bool value_changed   = m_vertical_scroll_value != value;
    m_vertical_scroll_max   = maximum;
    m_vertical_scroll_page  = page;
    m_vertical_scroll_value = value;
    if (maximum_changed) {
        emit vertical_scroll_max_changed();
    }
    if (page_changed) {
        emit vertical_scroll_page_changed();
    }
    if (value_changed) {
        emit vertical_scroll_value_changed();
    }
}

void ScintillaQuick_item::set_horizontal_scroll_state(int maximum, int page, int value)
{
    maximum = std::max(0, maximum);
    page    = std::max(0, page);
    value   = std::clamp(value, 0, maximum);
    const bool maximum_changed = m_horizontal_scroll_max != maximum;
    const bool page_changed    = m_horizontal_scroll_page != page;
    const bool value_changed   = m_horizontal_scroll_value != value;
    m_horizontal_scroll_max   = maximum;
    m_horizontal_scroll_page  = page;
    m_horizontal_scroll_value = value;
    if (maximum_changed) {
        emit horizontal_scroll_max_changed();
    }
    if (page_changed) {
        emit horizontal_scroll_page_changed();
    }
    if (value_changed) {
        emit horizontal_scroll_value_changed();
    }
}

void ScintillaQuick_item::set_auto_line_number_margin(int margin, int padding)
{
    m_auto_line_number_margin   = margin >= 0 && margin < send(SCI_GETMARGINS) ? margin : -1;
    m_line_number_margin_padding = std::max(0, padding);
    if (m_auto_line_number_margin >= 0) {
        send(SCI_SETMARGINTYPEN, m_auto_line_number_margin, SC_MARGIN_NUMBER);
        update_auto_line_number_margin();
    }
}

void ScintillaQuick_item::update_auto_line_number_margin()
{
    if (m_auto_line_number_margin < 0 || m_auto_line_number_margin >= send(SCI_GETMARGINS)) {
        return;
    }
    const int line_count = std::max(1, static_cast<int>(send(SCI_GETLINECOUNT)));
    const QByteArray sample(QString::number(line_count).size(), '9');
    const int width = static_cast<int>(sends(SCI_TEXTWIDTH, STYLE_LINENUMBER, sample.constData()))
        + m_line_number_margin_padding;
    if (send(SCI_GETMARGINWIDTHN, m_auto_line_number_margin) != width) {
        send(SCI_SETMARGINWIDTHN, m_auto_line_number_margin, width);
    }
}

void ScintillaQuick_item::reset_tracked_scroll_width(bool discard_measurements)
{
    if (!m_core) {
        return;
    }

    if (!m_core->WndProc(Message::GetScrollWidthTracking, 0, 0)) {
        return;
    }

    m_core->invalidate_tracked_scroll_width(discard_measurements);
}

// taken from QScintilla
void ScintillaQuick_item::setStylesFont(const QFont& f, int style)
{
    const QByteArray family = f.family().toUtf8();
    qreal point_size = f.pointSizeF();
    if (point_size <= 0.0 && f.pixelSize() > 0) {
        const QScreen* const screen = window() ? window()->screen() : QGuiApplication::primaryScreen();
        const qreal logical_dpi_y = std::max<qreal>(1.0, screen ? screen->logicalDotsPerInchY() : 96.0);
        point_size = static_cast<qreal>(f.pixelSize()) * 72.0 / logical_dpi_y;
    }

    send(SCI_STYLESETFONT,           style, reinterpret_cast<sptr_t>(family.constData()));
    if (point_size > 0.0) {
        send(SCI_STYLESETSIZEFRACTIONAL, style, long(point_size * SC_FONT_SIZE_MULTIPLIER));
    }

    send(SCI_STYLESETWEIGHT, style, static_cast<int>(f.weight()));

    send(SCI_STYLESETITALIC, style, f.italic());
    send(SCI_STYLESETUNDERLINE, style, f.underline());

    // Tie the font settings of the default style to that of style 0 (the style
    // conventionally used for whitespace by lexers).  This is needed so that
    // fold marks, indentations, edge columns etc are set properly.
    if (style == 0) {
        setStylesFont(f, STYLE_DEFAULT);
    }
}

void ScintillaQuick_item::cursorChangedUpdateMarker()
{
    emit qGuiApp->inputMethod()->cursorRectangleChanged(); // IMPORTANT: this moves the handle !!! see:
                                                           // QQuickTextControl::updateCursorRectangle()
    emit qGuiApp->inputMethod()->anchorRectangleChanged();
    emit cursorPositionChanged();
}

void ScintillaQuick_item::request_caret_blink_update()
{
    if (!m_render_data || !m_updates_enabled) {
        return;
    }
    m_render_data->snapshot_dirty = true;
    polish();
    update();
}

void register_scintilla_type()
{
    register_notification_metatypes();
    qmlRegisterType<ScintillaQuick_item>("ScintillaQuick", 1, 0, "ScintillaQuick_item");
}
