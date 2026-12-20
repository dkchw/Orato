#include "ChatView.h"
#include "FlowLayout.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPainter>
#include <QKeyEvent>
#include <QInputMethodEvent>
#include <QScrollBar>
#include <QTextLayout>

namespace OratoV2 {

// -----------------------------------------------------------------------------
// ChatModel
// -----------------------------------------------------------------------------
ChatModel::ChatModel(QObject *parent)
    : QAbstractListModel(parent) {}

int ChatModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_filtered.size();
}

QVariant ChatModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_filtered.size()) return {};
    const auto &m = m_filtered[index.row()];
    switch (role) {
        case Qt::DisplayRole:
        case TextRole: return m.text;
        case MessageIdRole: return m.id;
        case RoleRole: return toString(m.role);
        case OriginRole: return toString(m.origin);
        case StateRole: return toString(m.state);
        case TimestampRole: return m.startUs >= 0 ? formatDurationUs(m.startUs, true) : QString();
        case SourceRole: return m.source;
        case CueIdRole: return m.cueId;
        case StartUsRole: return m.startUs;
        case EndUsRole: return m.endUs;
        case PlayedEndUsRole: return m.playedEndUs;
        case ReceivedEndUsRole: return m.receivedEndUs;
        case ResponseIdRole: return m.responseId;
        case BookmarkedRole: return m.bookmarked;
        case SyntheticPathRole: return m.syntheticTtsPath;
        case LanguageRole: return m.language;
        default: return {};
    }
}

void ChatModel::setAllMessages(const QList<ThreadMessage> &msgs) {
    m_all = msgs;
    rebuildFiltered();
}

void ChatModel::upsertMessage(const ThreadMessage &msg) {
    bool found = false;
    for (int i = 0; i < m_all.size(); ++i) {
        if (m_all[i].id == msg.id) {
            m_all[i] = msg;
            found = true;
            break;
        }
    }
    if (!found) m_all.append(msg);

    // Update single visible row in place (keeps streaming bubble stable, preserves selection & scroll!)
    int visRow = rowForMessageId(msg.id);
    if (visRow >= 0 && matchesFilter(msg)) {
        m_filtered[visRow] = msg;
        QModelIndex idx = index(visRow);
        emit dataChanged(idx, idx);
    } else {
        rebuildFiltered();
    }
}

void ChatModel::setFilter(const QString &query, bool bookmarksOnly, const QString &langFilter, const QString &tagFilter) {
    m_query = query.trimmed().toLower();
    m_bookmarksOnly = bookmarksOnly;
    m_langFilter = langFilter.trimmed().toLower();
    m_tagFilter = tagFilter.trimmed().toUpper();
    rebuildFiltered();
}

void ChatModel::setHighlightedCueIds(const QStringList &cueIds) {
    m_highlightedCueIds = cueIds;
    if (!m_filtered.isEmpty()) {
        emit dataChanged(index(0), index(m_filtered.size() - 1));
    }
}

bool ChatModel::messageAtRow(int row, ThreadMessage &out) const {
    if (row < 0 || row >= m_filtered.size()) return false;
    out = m_filtered[row];
    return true;
}

int ChatModel::rowForMessageId(const QString &id) const {
    for (int i = 0; i < m_filtered.size(); ++i) {
        if (m_filtered[i].id == id) return i;
    }
    return -1;
}

bool ChatModel::matchesFilter(const ThreadMessage &m) const {
    if (m_bookmarksOnly && !m.bookmarked) return false;
    if (!m_langFilter.isEmpty() && m_langFilter != "all" && m.language.toLower() != m_langFilter) return false;
    if (!m_tagFilter.isEmpty() && m_tagFilter != "ALL" && !m.tags.contains(m_tagFilter)) return false;
    if (!m_query.isEmpty() && !m.text.toLower().contains(m_query) && !m.source.toLower().contains(m_query)) return false;
    return true;
}

void ChatModel::rebuildFiltered() {
    beginResetModel();
    m_filtered.clear();
    for (const auto &m : m_all) {
        if (matchesFilter(m)) m_filtered.append(m);
    }
    endResetModel();
}

// -----------------------------------------------------------------------------
// ChatBubbleDelegate
// -----------------------------------------------------------------------------
ChatBubbleDelegate::ChatBubbleDelegate(ChatModel *model, QObject *parent)
    : QStyledItemDelegate(parent), m_model(model) {}

void ChatBubbleDelegate::paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const {
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);

    const QString role = idx.data(ChatModel::RoleRole).toString();
    const QString origin = idx.data(ChatModel::OriginRole).toString();
    const QString state = idx.data(ChatModel::StateRole).toString();
    const QString ts = idx.data(ChatModel::TimestampRole).toString();
    const QString text = idx.data(ChatModel::TextRole).toString();
    const QString cueId = idx.data(ChatModel::CueIdRole).toString();
    const bool bookmarked = idx.data(ChatModel::BookmarkedRole).toBool();
    const bool isMe = (role == "me");
    const bool isSelected = (opt.state & QStyle::State_Selected);
    const bool isOverlapHi = m_model && !cueId.isEmpty() && m_model->highlightedCueIds().contains(cueId);

    const int marginX = 10;
    const int marginY = 4;
    const int maxBubbleW = std::max(240, static_cast<int>(opt.rect.width() * 0.78));
    const int bx = isMe ? (opt.rect.right() - maxBubbleW - marginX) : (opt.rect.left() + marginX);
    QRect bubble(bx, opt.rect.top() + marginY, maxBubbleW, opt.rect.height() - marginY * 2);

    QColor bg = isMe ? QColor(14, 58, 52) : QColor(24, 42, 52);
    if (origin == "local_note") bg = QColor(16, 48, 56);
    QColor border = isSelected ? QColor(94, 234, 212)
                  : isOverlapHi ? QColor(251, 191, 36)
                  : (isMe ? QColor(45, 110, 98) : QColor(52, 82, 98));

    p->setBrush(bg);
    p->setPen(QPen(border, (isSelected || isOverlapHi) ? 2 : 1));
    p->drawRoundedRect(bubble, 8, 8);

    // Header metadata line
    QStringList meta;
    meta << role.toUpper();
    meta << QString(origin).replace('_', ' ').toUpper();
    if (!ts.isEmpty()) meta << ts;
    if (state == "interrupted") meta << QStringLiteral("INTERRUPTED");
    else if (state == "draft") meta << QStringLiteral("DRAFT");
    else if (state == "streaming") meta << QStringLiteral("STREAMING…");
    else if (state == "local_only") meta << QStringLiteral("LOCAL NOTE");
    else if (state == "failed") meta << QStringLiteral("FAILED");
    if (bookmarked) meta << QStringLiteral("★");

    QFont mf = opt.font;
    mf.setPointSize(8);
    mf.setBold(true);
    p->setFont(mf);
    p->setPen(isMe ? QColor(110, 231, 183) : QColor(252, 211, 77));
    p->drawText(bubble.adjusted(12, 8, -12, 0), Qt::AlignLeft | Qt::AlignTop, meta.join("  /  "));

    // Body text (grey for provisional draft!)
    QFont bf = opt.font;
    bf.setPointSize(10);
    p->setFont(bf);
    p->setPen(state == "draft" ? QColor(148, 163, 184) : QColor(241, 245, 249));
    QRect textRect = bubble.adjusted(12, 26, -12, -10);
    p->drawText(textRect, Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, text);

    p->restore();
}

QSize ChatBubbleDelegate::sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &idx) const {
    int width = opt.rect.width() > 100 ? opt.rect.width() : 640;
    int maxBubbleW = std::max(240, static_cast<int>(width * 0.78)) - 24;
    QFont bf = opt.font;
    bf.setPointSize(10);
    QFontMetrics fm(bf);
    QString text = idx.data(ChatModel::TextRole).toString();
    QRect br = fm.boundingRect(QRect(0, 0, maxBubbleW, 10000), Qt::TextWordWrap, text);
    return QSize(width, std::max(58, br.height() + 44));
}

// -----------------------------------------------------------------------------
// ComposerEdit (IME-safe)
// -----------------------------------------------------------------------------
ComposerEdit::ComposerEdit(QWidget *parent)
    : QPlainTextEdit(parent) {
    setMaximumHeight(92);
    setMinimumHeight(48);
    setPlaceholderText(tr("Write a local note or ask AI… (Enter sends outside IME composition; Shift+Enter adds a newline)"));
    setStyleSheet(
        "QPlainTextEdit { background: #0f1d24; color: #f8fafc; border: 1px solid #2b4c5b; border-radius: 6px; padding: 6px 10px; font-size: 12px; }"
        "QPlainTextEdit:focus { border-color: #34d399; }"
    );
}

void ComposerEdit::inputMethodEvent(QInputMethodEvent *event) {
    m_inImeComposition = !event->preeditString().isEmpty();
    QPlainTextEdit::inputMethodEvent(event);
}

void ComposerEdit::keyPressEvent(QKeyEvent *event) {
    if (!m_inImeComposition &&
        (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        !(event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier))) {
        emit submitRequested();
        event->accept();
        return;
    }
    QPlainTextEdit::keyPressEvent(event);
}

// -----------------------------------------------------------------------------
// ChatView
// -----------------------------------------------------------------------------
ChatView::ChatView(QWidget *parent)
    : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    // Search & filter bar
    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);
    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setPlaceholderText(tr("Search thread…"));
    filterRow->addWidget(m_searchEdit, 1);

    m_bookmarkFilter = new QCheckBox(tr("★ Bookmarked"), this);
    filterRow->addWidget(m_bookmarkFilter);

    m_langFilter = new QComboBox(this);
    m_langFilter->addItems({"all", "de", "en", "vi"});
    filterRow->addWidget(m_langFilter);

    m_tagFilter = new QComboBox(this);
    m_tagFilter->addItems({"ALL", "G", "N", "P", "S", "V"});
    filterRow->addWidget(m_tagFilter);

    m_jumpLiveBtn = new QPushButton(tr("Jump to live"), this);
    m_jumpLiveBtn->setStyleSheet("background: #14323c; color: #5eead4; font-weight: 600; padding: 4px 10px; border-radius: 4px;");
    filterRow->addWidget(m_jumpLiveBtn);
    root->addLayout(filterRow);

    // Thread list
    m_model = new ChatModel(this);
    m_listView = new QListView(this);
    m_listView->setModel(m_model);
    m_listView->setItemDelegate(new ChatBubbleDelegate(m_model, m_listView));
    m_listView->setResizeMode(QListView::Adjust);
    m_listView->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_listView->setStyleSheet("QListView { background: #0c1920; border: 1px solid #1e3d49; border-radius: 8px; outline: none; }");
    root->addWidget(m_listView, 1);

    // Selected bubble action strip
    auto *actBar = new QWidget(this);
    actBar->setStyleSheet("background: #10242c; border: 1px solid #204250; border-radius: 6px;");
    auto *actFlow = new FlowLayout(actBar, 4, 5, 4);

    m_selLabel = new QLabel(tr("Select a message:"), actBar);
    m_selLabel->setStyleSheet("color: #94a3b8; font-size: 11px; padding: 0 4px;");
    actFlow->addWidget(m_selLabel);

    auto mk = [&](const QString &t) {
        auto *b = new QPushButton(t, actBar);
        b->setEnabled(false);
        b->setStyleSheet("QPushButton { background: #1d3642; color: #e2e8f0; border: 1px solid #305262; border-radius: 4px; padding: 3px 8px; font-size: 11px; } QPushButton:disabled { color: #64748b; }");
        actFlow->addWidget(b);
        return b;
    };
    m_playBtn = mk(tr("Play original"));
    m_exchangeBtn = mk(tr("Hear exchange"));
    m_loopBtn = mk(tr("Loop"));
    m_inspectBtn = mk(tr("Inspect interruption"));
    m_timelineBtn = mk(tr("Show on timeline"));
    m_bookmarkBtn = mk(tr("Bookmark ★"));
    m_editBtn = mk(tr("Edit text"));
    m_reviewBtn = mk(tr("Review / Corrections"));
    root->addWidget(actBar);

    // Multiline composer
    auto *compBox = new QWidget(this);
    compBox->setStyleSheet("background: #10242c; border: 1px solid #204250; border-radius: 8px;");
    auto *compLay = new QVBoxLayout(compBox);
    compLay->setContentsMargins(8, 8, 8, 8);
    compLay->setSpacing(6);

    m_composer = new ComposerEdit(compBox);
    compLay->addWidget(m_composer);

    auto *compBottom = new QHBoxLayout();
    m_destLabel = new QLabel(tr("Local note · $0 API (private by default)"), compBox);
    m_destLabel->setStyleSheet("color: #5eead4; font-size: 11px; font-weight: 600;");
    compBottom->addWidget(m_destLabel, 1);

    m_saveNoteBtn = new QPushButton(tr("Save note"), compBox);
    m_saveNoteBtn->setStyleSheet("background: #059669; color: white; font-weight: 700; padding: 5px 12px; border-radius: 5px;");
    compBottom->addWidget(m_saveNoteBtn);

    m_askAiBtn = new QPushButton(tr("Ask AI…"), compBox);
    m_askAiBtn->setStyleSheet("background: #2563eb; color: white; font-weight: 700; padding: 5px 12px; border-radius: 5px;");
    compBottom->addWidget(m_askAiBtn);
    compLay->addLayout(compBottom);

    root->addWidget(compBox);

    // Connections
    auto applyFilter = [this]() {
        m_model->setFilter(m_searchEdit->text(), m_bookmarkFilter->isChecked(),
                           m_langFilter->currentText(), m_tagFilter->currentText());
    };
    connect(m_searchEdit, &QLineEdit::textChanged, this, applyFilter);
    connect(m_bookmarkFilter, &QCheckBox::toggled, this, applyFilter);
    connect(m_langFilter, &QComboBox::currentTextChanged, this, applyFilter);
    connect(m_tagFilter, &QComboBox::currentTextChanged, this, applyFilter);

    connect(m_listView->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int val) {
        auto *sb = m_listView->verticalScrollBar();
        m_followLive = (val >= sb->maximum() - 12);
    });
    connect(m_jumpLiveBtn, &QPushButton::clicked, this, [this]() {
        m_followLive = true;
        m_listView->scrollToBottom();
    });

    connect(m_listView->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this]() {
        updateActionBar();
        ThreadMessage m;
        if (selectedMessage(m)) emit messageSelected(m);
    });

    auto emitSel = [this](auto sig) {
        ThreadMessage m;
        if (selectedMessage(m)) (this->*sig)(m);
    };
    connect(m_playBtn, &QPushButton::clicked, this, [emitSel]() { emitSel(&ChatView::playMessageRequested); });
    connect(m_exchangeBtn, &QPushButton::clicked, this, [emitSel]() { emitSel(&ChatView::hearExchangeRequested); });
    connect(m_loopBtn, &QPushButton::clicked, this, [emitSel]() { emitSel(&ChatView::loopMessageRequested); });
    connect(m_inspectBtn, &QPushButton::clicked, this, [emitSel]() { emitSel(&ChatView::inspectInterruptionRequested); });
    connect(m_timelineBtn, &QPushButton::clicked, this, [emitSel]() { emitSel(&ChatView::showOnTimelineRequested); });
    connect(m_editBtn, &QPushButton::clicked, this, [emitSel]() { emitSel(&ChatView::editRequested); });
    connect(m_reviewBtn, &QPushButton::clicked, this, [emitSel]() { emitSel(&ChatView::reviewRequested); });
    connect(m_bookmarkBtn, &QPushButton::clicked, this, [this]() {
        ThreadMessage m;
        if (selectedMessage(m)) emit bookmarkToggled(m.id);
    });

    auto submitNote = [this]() {
        QString t = m_composer->toPlainText().trimmed();
        if (t.isEmpty()) return;
        m_composer->clear();
        emit localNoteSubmitted(t);
    };
    connect(m_saveNoteBtn, &QPushButton::clicked, this, submitNote);
    connect(m_composer, &ComposerEdit::submitRequested, this, submitNote);
    connect(m_askAiBtn, &QPushButton::clicked, this, [this]() {
        QString t = m_composer->toPlainText().trimmed();
        if (t.isEmpty()) return;
        emit askAiRequested(t);
    });
}

void ChatView::setDestinationLabel(const QString &label) {
    m_destLabel->setText(label);
}

void ChatView::highlightOverlappingCues(const QStringList &cueIds) {
    m_model->setHighlightedCueIds(cueIds);
}

void ChatView::selectMessageById(const QString &msgId) {
    int row = m_model->rowForMessageId(msgId);
    if (row >= 0) {
        QModelIndex idx = m_model->index(row);
        m_listView->setCurrentIndex(idx);
        m_listView->scrollTo(idx);
    }
}

void ChatView::refreshFromMessages(const QList<ThreadMessage> &msgs) {
    QString keepId;
    ThreadMessage sel;
    if (selectedMessage(sel)) keepId = sel.id;
    int oldScroll = m_listView->verticalScrollBar()->value();

    m_model->setAllMessages(msgs);
    if (!keepId.isEmpty()) {
        int r = m_model->rowForMessageId(keepId);
        if (r >= 0) m_listView->setCurrentIndex(m_model->index(r));
    }
    if (m_followLive) m_listView->scrollToBottom();
    else m_listView->verticalScrollBar()->setValue(oldScroll);
    updateActionBar();
}

void ChatView::upsertMessage(const ThreadMessage &msg) {
    m_model->upsertMessage(msg);
    if (m_followLive) m_listView->scrollToBottom();
    updateActionBar();
}

bool ChatView::selectedMessage(ThreadMessage &out) const {
    QModelIndex idx = m_listView->currentIndex();
    return idx.isValid() && m_model->messageAtRow(idx.row(), out);
}

void ChatView::updateActionBar() {
    ThreadMessage m;
    if (!selectedMessage(m)) {
        m_selLabel->setText(tr("Select a message:"));
        for (auto *b : {m_playBtn, m_exchangeBtn, m_loopBtn, m_inspectBtn, m_timelineBtn, m_bookmarkBtn, m_editBtn, m_reviewBtn}) {
            b->setEnabled(false);
        }
        return;
    }
    const bool hasAudio = (m.startUs >= 0 && m.endUs > m.startUs);
    const bool interrupted = (m.state == DeliveryState::Interrupted && !m.responseId.isEmpty());
    m_selLabel->setText(QString("%1 · %2").arg(toString(m.role).toUpper(), m.startUs >= 0 ? formatDurationUs(m.startUs) : toString(m.origin)));
    m_playBtn->setEnabled(hasAudio);
    m_exchangeBtn->setEnabled(hasAudio);
    m_loopBtn->setEnabled(hasAudio);
    m_inspectBtn->setEnabled(interrupted);
    m_timelineBtn->setEnabled(hasAudio);
    m_bookmarkBtn->setEnabled(true);
    m_bookmarkBtn->setText(m.bookmarked ? tr("Unbookmark ★") : tr("Bookmark ★"));
    m_editBtn->setEnabled(!m.cueId.isEmpty());
    m_reviewBtn->setEnabled(!m.cueId.isEmpty());
}

} // namespace OratoV2
