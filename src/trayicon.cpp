#include "trayicon.h"

#include <malloc.h>

#include <QAction>
#include <QFont>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QSettings>
#include <QSystemTrayIcon>

TrayIcon::TrayIcon(QObject *parent)
    : QObject(parent)
    , m_closeToTray(QSettings().value(QStringLiteral("ui/closeToTray"), false).toBool())
{
    // A panel with a StatusNotifier host may start after us (login race) or be restarted.
    m_retry.setInterval(15000);
    connect(&m_retry, &QTimer::timeout, this, &TrayIcon::ensureTray);
    ensureTray();
    m_retry.start();
}

void TrayIcon::ensureTray()
{
    const bool hostPresent = QSystemTrayIcon::isSystemTrayAvailable();
    if (m_tray && m_tray->isVisible() && hostPresent) {
        return;
    }
    const bool was = available();
    if (!hostPresent) {
        if (m_tray) {
            m_tray->hide();
        }
    } else {
        if (!m_tray) {
            m_tray = new QSystemTrayIcon(QIcon(render(m_unread)), this);
            m_tray->setToolTip(QStringLiteral("Vela"));
            m_menu = new QMenu;
            connect(m_menu->addAction(tr("Open Vela")), &QAction::triggered, this, &TrayIcon::showRequested);
            connect(m_menu->addAction(tr("Check for new mail")), &QAction::triggered, this, &TrayIcon::syncRequested);
            m_menu->addSeparator();
            connect(m_menu->addAction(tr("Quit window (keep syncing)")), &QAction::triggered, this,
                    &TrayIcon::quitRequested);
            connect(m_menu->addAction(tr("Quit and stop background sync")), &QAction::triggered, this,
                    &TrayIcon::quitAllRequested);
            m_tray->setContextMenu(m_menu);
            connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
                if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick
                    || reason == QSystemTrayIcon::MiddleClick) {
                    emit showRequested();
                }
            });
        }
        m_tray->show();
        m_tray->setIcon(QIcon(render(m_unread)));
    }
    if (was != available()) {
        emit availableChanged();
    }
}

TrayIcon::~TrayIcon()
{
    delete m_menu;
}

bool TrayIcon::available() const
{
    return m_tray != nullptr && m_tray->isVisible() && QSystemTrayIcon::isSystemTrayAvailable();
}

void TrayIcon::trimMemory()
{
    malloc_trim(0);
}

void TrayIcon::setCloseToTray(bool enabled)
{
    if (m_closeToTray == enabled) {
        return;
    }
    m_closeToTray = enabled;
    QSettings().setValue(QStringLiteral("ui/closeToTray"), enabled);
    emit closeToTrayChanged();
}

void TrayIcon::setUnread(int count)
{
    m_unread = count;
    if (!m_tray) {
        return;
    }
    m_tray->setIcon(QIcon(render(count)));
    m_tray->setToolTip(count > 0 ? tr("Vela — %n unread", nullptr, count) : QStringLiteral("Vela"));
}

QPixmap TrayIcon::render(int unread)
{
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(QStringLiteral("#5b6cff")));
    p.drawRoundedRect(QRectF(4, 12, 56, 40), 8, 8);
    p.setPen(QPen(Qt::white, 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolyline(QPolygonF{QPointF(10, 20), QPointF(32, 38), QPointF(54, 20)});
    if (unread > 0) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(QStringLiteral("#ef4444")));
        p.drawEllipse(QRectF(32, 0, 32, 32));
        p.setPen(Qt::white);
        QFont font;
        font.setBold(true);
        font.setPixelSize(unread > 9 ? 17 : 22);
        p.setFont(font);
        p.drawText(QRectF(32, 0, 32, 32), Qt::AlignCenter, unread > 99 ? QStringLiteral("99+") : QString::number(unread));
    }
    return pixmap;
}
