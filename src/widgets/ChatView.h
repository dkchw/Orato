#pragma once

#include <QAbstractListModel>
#include <QWidget>
#include <QListView>
#include <QLineEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QLabel>
#include <QStyledItemDelegate>
#include "../conversation/ConversationTypes.h"
#include "../conversation/TimelineIndex.h"

namespace OratoV2 {

// QAbstractListModel presenting filtered thread messages without reloading or losing selection/scroll.
class ChatModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Roles {
        MessageIdRole = Qt::UserRole + 1,
        RoleRole,
        OriginRole,
        StateRole,
        TextRole,
        TimestampRole,
        SourceRole,
        CueIdRole,
        StartUsRole,
        EndUsRole,
        PlayedEndUsRole,
        ReceivedEndUsRole,
        ResponseIdRole,
        BookmarkedRole,
        SyntheticPathRole,
        LanguageRole
    };

    explicit ChatModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;

    void setAllMessages(const QList<ThreadMessage> &msgs);
    void upsertMessage(const ThreadMessage &msg);
    void setFilter(const QString &query, bool bookmarksOnly, const QString &langFilter, const QString &tagFilter);
    void setHighlightedCueIds(const QStringList &cueIds);
    QStringList highlightedCueIds() const { return m_highlightedCueIds; }
    bool messageAtRow(int row, ThreadMessage &out) const;
    int rowForMessageId(const QString &id) const;

private:
    void rebuildFiltered();
    bool matchesFilter(const ThreadMessage &m) const;

    QList<ThreadMessage> m_all;
    QList<ThreadMessage> m_filtered;
    QString m_query;
    bool m_bookmarksOnly = false;
    QString m_langFilter;
    QString m_tagFilter;
    QStringList m_highlightedCueIds;
};

class ChatBubbleDelegate : public QStyledItemDelegate {
    Q_OBJECT
public:
    explicit ChatBubbleDelegate(ChatModel *model, QObject *parent = nullptr);
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
private:
    ChatModel *m_model = nullptr;
};

// IME-safe multiline composer (Enter sends outside IME composition; Shift+Enter adds newline).
class ComposerEdit : public QPlainTextEdit {
    Q_OBJECT
public:
    explicit ComposerEdit(QWidget *parent = nullptr);
    bool isComposingIme() const { return m_inImeComposition; }
signals:
    void submitRequested();
protected:
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
private:
    bool m_inImeComposition = false;
};

// Complete Chat View: searchable chronological thread, bubble action bar, Jump to live, IME-safe composer.
class ChatView : public QWidget {
    Q_OBJECT

public:
    explicit ChatView(QWidget *parent = nullptr);

    ChatModel* model() const { return m_model; }
    ComposerEdit* composer() const { return m_composer; }
    QString draftText() const { return m_composer->toPlainText(); }
    void setDraftText(const QString &t) { m_composer->setPlainText(t); }
    void setDestinationLabel(const QString &label);
    void setSearchVisible(bool visible);
    bool isSearchVisible() const;
    void highlightOverlappingCues(const QStringList &cueIds);
    void selectMessageById(const QString &msgId);
    void refreshFromMessages(const QList<ThreadMessage> &msgs);
    void upsertMessage(const ThreadMessage &msg);

signals:
    void localNoteSubmitted(const QString &text);
    void askAiRequested(const QString &text);
    void playMessageRequested(const ThreadMessage &msg);
    void hearExchangeRequested(const ThreadMessage &msg);
    void loopMessageRequested(const ThreadMessage &msg);
    void inspectInterruptionRequested(const ThreadMessage &msg);
    void showOnTimelineRequested(const ThreadMessage &msg);
    void bookmarkToggled(const QString &messageId);
    void editRequested(const ThreadMessage &msg);
    void reviewRequested(const ThreadMessage &msg);
    void messageSelected(const ThreadMessage &msg);

private:
    bool selectedMessage(ThreadMessage &out) const;
    void updateActionBar();

    ChatModel *m_model = nullptr;
    QListView *m_listView = nullptr;
    QWidget *m_filterContainer = nullptr;
    QLineEdit *m_searchEdit = nullptr;
    QCheckBox *m_bookmarkFilter = nullptr;
    QComboBox *m_langFilter = nullptr;
    QComboBox *m_tagFilter = nullptr;
    QPushButton *m_jumpLiveBtn = nullptr;
    bool m_followLive = true;

    // Context action bar for selected bubble
    QWidget *m_actionBar = nullptr;
    QLabel *m_selLabel = nullptr;
    QPushButton *m_playBtn = nullptr;
    QPushButton *m_bookmarkBtn = nullptr;
    QPushButton *m_reviewBtn = nullptr;
    QPushButton *m_moreBtn = nullptr;
    QAction *m_exchangeAct = nullptr;
    QAction *m_loopAct = nullptr;
    QAction *m_inspectAct = nullptr;
    QAction *m_timelineAct = nullptr;
    QAction *m_editAct = nullptr;

    // Multiline composer
    ComposerEdit *m_composer = nullptr;
    QLabel *m_destLabel = nullptr;
    QPushButton *m_saveNoteBtn = nullptr;
    QPushButton *m_askAiBtn = nullptr;
};

} // namespace OratoV2
