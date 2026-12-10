// Copyright (c) 2026, Ioannis Makris
// Licensed under the BSD 2-Clause License, see LICENSE file for details.

#include "scintillaquick_validation_access.h"
#include "scintillaquick_source_preview_raster_p.h"

#include <QElapsedTimer>
#include <QDebug>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QQuickWindow>
#include <QThread>
#include <QTimer>

#ifdef Q_OS_WASM
#include <emscripten.h>
#endif

#include <memory>

namespace {

using Access = Scintilla::Internal::ScintillaQuick_validation_access;
using Worker = ScintillaQuick_preview::Raster_worker;

QString document(int lines, const QString& prefix)
{
    QString text;
    for (int line = 0; line < lines; ++line)
        text += QStringLiteral("int %1_%2 = %2; // bounded source preview\n").arg(prefix).arg(line);
    return text;
}

// The harness is asynchronous too: no blocking processEvents loop or nested
// event loop can accidentally make a broken browser pipeline appear to work.
class Preview_test : public QObject
{
public:
    Preview_test()
        : m_editor(m_window.contentItem()), m_poll(this), m_timeout(this)
    {
        m_window.setTitle(QStringLiteral("ScintillaQuick threadless preview regression"));
        m_window.resize(800, 600);
        m_window.setColor(QColor("#202124"));
        m_editor.setSize(QSizeF(680, 600));
        m_editor.setProperty("font", QFont(QStringLiteral("Cousine"), 11));
        m_editor.send(SCI_STYLESETFORE, STYLE_DEFAULT, 0xeeeeee);
        m_editor.send(SCI_STYLESETBACK, STYLE_DEFAULT, 0x242120);
        m_editor.send(SCI_STYLECLEARALL);
        m_poll.setInterval(5);
        m_timeout.setSingleShot(true);
        connect(&m_poll, &QTimer::timeout, this, [this] { poll(); });
        connect(&m_timeout, &QTimer::timeout, this, [this] {
            finish(false, QStringLiteral("Source preview did not publish before the timeout"));
        });
    }

    void start()
    {
        m_elapsed.start();
#if QT_CONFIG(thread)
        finish(false, QStringLiteral("This regression requires a threadless Qt build"));
#else
        m_editor.setProperty("text", document(512, QStringLiteral("initial")));
        if (!create_preview()) return;
        m_window.show();
        m_poll.start();
        m_timeout.start(30000);
#endif
    }

private:
    enum class Phase { Initial, Replacement, Deletion, Recovery, Finished };

    bool create_preview()
    {
        m_preview = std::make_unique<ScintillaQuick_source_preview>(m_window.contentItem());
        m_preview->setPosition(QPointF(690, 0));
        m_preview->setSize(QSizeF(96, 600));
        m_preview->set_editor(&m_editor);
        m_preview->set_viewport_color(QColor("#4488ff"));
        m_worker = m_preview->findChild<Worker*>();
        if (!m_worker || m_worker->thread() != QThread::currentThread()) {
            finish(false, QStringLiteral("Threadless worker is not owned by the preview on its GUI thread"));
            return false;
        }
        connect(m_worker, &Worker::chunk_finished, this,
            [this](quint64 serial, bool final, const QImage&, bool allocation_failed) {
                if (allocation_failed) {
                    finish(false, QStringLiteral("Preview image allocation failed"));
                    return;
                }
                ++m_chunks;
                if (m_phase == Phase::Replacement && !final && !m_replaced) {
                    // This direct callback runs before the queued acknowledgement.
                    // Change the editor while an old-generation chunk is in flight.
                    m_cancelled_serial = serial;
                    m_replaced = true;
                    m_editor.setProperty("text", m_replacement);
                } else if (m_phase == Phase::Deletion && !final && !m_delete_scheduled) {
                    m_delete_scheduled = true;
                    // The preceding queued acknowledgement posts another chunk.
                    // Delete before that chunk runs, after consume() has returned.
                    QMetaObject::invokeMethod(this, [this] {
                        m_preview.reset();
                        if (m_worker) {
                            finish(false, QStringLiteral("Destroying the preview retained its queued worker"));
                            return;
                        }
                        m_checks.append(QStringLiteral("destroyed preview cancels queued raster work"));
                        m_phase = Phase::Recovery;
                        m_editor.setProperty("text", QStringLiteral("int recovered = 42;\n"));
                        create_preview();
                    }, Qt::QueuedConnection);
                }
            }, Qt::DirectConnection);
        return true;
    }

    void poll()
    {
        if (!m_preview || m_phase == Phase::Finished) return;
        ++m_event_turns;
        const quint64 serial = Access::preview_image_serial(*m_preview);
        if (m_phase == Phase::Initial && serial) {
            if (m_chunks < 2) {
                finish(false, QStringLiteral("Large source did not use multiple bounded chunks"));
                return;
            }
            m_checks.append(QStringLiteral("single-threaded queued chunks publish a source image"));
            m_phase = Phase::Replacement;
            m_replacement = document(257, QStringLiteral("replacement"));
            m_editor.setProperty("text", document(4096, QStringLiteral("cancelled")));
        } else if (m_phase == Phase::Replacement && m_replaced && serial > m_cancelled_serial) {
            if (m_editor.property("text").toString() != m_replacement) {
                finish(false, QStringLiteral("Preview replacement altered the source document"));
                return;
            }
            m_replacement_serial = serial;
            m_checks.append(QStringLiteral("replacement while raster work is pending publishes only a newer generation"));
            m_preview.reset();
            m_phase = Phase::Deletion;
            m_editor.setProperty("text", document(4096, QStringLiteral("destroyed")));
            create_preview();
        } else if (m_phase == Phase::Recovery && serial) {
            m_checks.append(QStringLiteral("new preview publishes after pending predecessor is destroyed"));
            finish(true, {});
        }
    }

    void finish(bool ok, const QString& error)
    {
        if (m_phase == Phase::Finished) return;
        m_phase = Phase::Finished;
        m_poll.stop();
        m_timeout.stop();
        const QJsonObject result {
            {"ok", ok}, {"error", error}, {"checks", m_checks},
            {"threadSupport", bool(QT_CONFIG(thread))}, {"chunks", m_chunks},
            {"eventTurns", m_event_turns}, {"elapsedMs", m_elapsed.elapsed()},
            {"cancelledSerial", double(m_cancelled_serial)},
            {"replacementSerial", double(m_replacement_serial)}
        };
        const QByteArray json = QJsonDocument(result).toJson(QJsonDocument::Compact);
#ifdef Q_OS_WASM
        EM_ASM({ globalThis.previewTestResult = JSON.parse(UTF8ToString($0)); }, json.constData());
#endif
        qInfo().noquote() << json;
    }

    QQuickWindow m_window;
    ScintillaQuick_item m_editor;
    std::unique_ptr<ScintillaQuick_source_preview> m_preview;
    QPointer<Worker> m_worker;
    QTimer m_poll;
    QTimer m_timeout;
    QElapsedTimer m_elapsed;
    QJsonArray m_checks;
    QString m_replacement;
    Phase m_phase = Phase::Initial;
    quint64 m_cancelled_serial = 0;
    quint64 m_replacement_serial = 0;
    int m_chunks = 0;
    int m_event_turns = 0;
    bool m_replaced = false;
    bool m_delete_scheduled = false;
};

} // namespace

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    if (QFontDatabase::addApplicationFont(":/fonts/Cousine/Cousine-Regular.ttf") < 0)
        qFatal("Cannot load the regression font");
    Preview_test test;
    QTimer::singleShot(0, &test, [&test] { test.start(); });
    return app.exec();
}
