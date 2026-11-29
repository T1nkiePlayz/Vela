#pragma once

#include <QObject>
#include <QTimer>

class QAction;
class QMenu;
class QSystemTrayIcon;

// System tray (StatusNotifierItem) entry for the UI process: unread badge,
// show/hide, sync now and quit. "Close to tray" keeps the window process alive
// when the window is closed; the background daemon syncs either way.
class TrayIcon final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
    Q_PROPERTY(bool closeToTray READ closeToTray WRITE setCloseToTray NOTIFY closeToTrayChanged)

public:
    explicit TrayIcon(QObject *parent = nullptr);
    ~TrayIcon() override;
    bool available() const;
    bool closeToTray() const { return m_closeToTray; }
    void setCloseToTray(bool enabled);
    Q_INVOKABLE void setUnread(int count);
    // Returns freed heap to the OS; called after the window hides to the tray.
    Q_INVOKABLE void trimMemory();
    static QPixmap render(int unread);

signals:
    void closeToTrayChanged();
    void availableChanged();
    void showRequested();
    void syncRequested();
    void quitRequested();
    void quitAllRequested();

private:
    // Creates the tray entry once a StatusNotifier host exists; retried until one does.
    void ensureTray();
    QTimer m_retry;
    int m_unread = 0;
    QSystemTrayIcon *m_tray = nullptr;
    QMenu *m_menu = nullptr;
    bool m_closeToTray = false;
};
