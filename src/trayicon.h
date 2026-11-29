#pragma once

#include <QObject>

class QAction;
class QMenu;
class QSystemTrayIcon;

// System tray (StatusNotifierItem) entry for the UI process: unread badge,
// show/hide, sync now and quit. "Close to tray" keeps the window process alive
// when the window is closed; the background daemon syncs either way.
class TrayIcon final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool closeToTray READ closeToTray WRITE setCloseToTray NOTIFY closeToTrayChanged)

public:
    explicit TrayIcon(QObject *parent = nullptr);
    ~TrayIcon() override;
    bool available() const;
    bool closeToTray() const { return m_closeToTray; }
    void setCloseToTray(bool enabled);
    Q_INVOKABLE void setUnread(int count);
    static QPixmap render(int unread);

signals:
    void closeToTrayChanged();
    void showRequested();
    void syncRequested();
    void quitRequested();

private:
    QSystemTrayIcon *m_tray = nullptr;
    QMenu *m_menu = nullptr;
    bool m_closeToTray = false;
};
