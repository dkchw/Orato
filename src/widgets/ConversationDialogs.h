#pragma once

#include <QDialog>
#include <QCheckBox>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QTimeEdit>
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QTableWidget>
#include <QPushButton>
#include "../conversation/ConversationController.h"
#include "../conversation/SessionExporter.h"

namespace OratoV2 {

class ResumeDialog : public QDialog {
    Q_OBJECT
public:
    explicit ResumeDialog(ConversationController *controller, QWidget *parent = nullptr);
    ResumeSelection selection() const { return m_selection; }

private:
    void updateRateSummary();
    ConversationController *m_controller = nullptr;
    ResumeSelection m_selection;

    QCheckBox *m_localCheck = nullptr;
    QCheckBox *m_voiceCheck = nullptr;
    QCheckBox *m_captionsCheck = nullptr;
    QCheckBox *m_autoRenewCheck = nullptr;
    QCheckBox *m_reconnectCheck = nullptr;
    QCheckBox *m_keepLocalOnCutoffCheck = nullptr;
    QCheckBox *m_continuityCheck = nullptr;
    QPlainTextEdit *m_continuityEdit = nullptr;
    QSpinBox *m_minutesSpin = nullptr;
    QCheckBox *m_useStopTimeCheck = nullptr;
    QTimeEdit *m_stopTimeEdit = nullptr;
    QSpinBox *m_idleSpin = nullptr;
    QLabel *m_priceSummary = nullptr;
};

class ResourcesDialog : public QDialog {
    Q_OBJECT
public:
    explicit ResourcesDialog(ConversationController *controller, QWidget *parent = nullptr);

private:
    void refreshDisplay();
    void applyLimits();

    ConversationController *m_controller = nullptr;
    QLabel *m_moneySummary = nullptr;
    QLabel *m_timeSummary = nullptr;
    QLabel *m_computerSummary = nullptr;
    QTableWidget *m_serviceTable = nullptr;

    QDoubleSpinBox *m_monthlySpin = nullptr;
    QDoubleSpinBox *m_dailySpin = nullptr;
    QDoubleSpinBox *m_takeSpin = nullptr;
    QDoubleSpinBox *m_reqSpin = nullptr;
    QDoubleSpinBox *m_reserveSpin = nullptr;
    QDoubleSpinBox *m_textCapSpin = nullptr;
    QSpinBox *m_dailyMinSpin = nullptr;
    QDoubleSpinBox *m_dataMbSpin = nullptr;
    QCheckBox *m_strictPricingCheck = nullptr;
    QComboBox *m_cutoffActionCombo = nullptr;
    QLineEdit *m_tzEdit = nullptr;
};

class AskAiPreviewDialog : public QDialog {
    Q_OBJECT
public:
    explicit AskAiPreviewDialog(ConversationController *controller,
                                const QString &userDraft,
                                const QList<ThreadMessage> &recentContext,
                                QWidget *parent = nullptr);

    QList<QPair<QString, QString>> selectedContextMessages() const;
    QStringList selectedContextIds() const;
    int maxOutputTokens() const;
    QString model() const;

private:
    void updateEstimate();
    ConversationController *m_controller = nullptr;
    QString m_userDraft;
    QList<ThreadMessage> m_context;
    QListWidget *m_ctxList = nullptr;
    QPlainTextEdit *m_ctxPreview = nullptr;
    QLineEdit *m_modelEdit = nullptr;
    QSpinBox *m_maxTokensSpin = nullptr;
    QLabel *m_policyLabel = nullptr;
    QLabel *m_costLabel = nullptr;
};

class ReviewDrawerDialog : public QDialog {
    Q_OBJECT
public:
    explicit ReviewDrawerDialog(ConversationController *controller,
                                const QString &cueId,
                                QWidget *parent = nullptr);

signals:
    void hearOriginalRequested(qint64 startUs, qint64 endUs);
    void hearExchangeRequested(qint64 startUs, qint64 endUs);
    void hearReplyRequested(const QString &responseId);
    void generateSyntheticExampleRequested(const QString &feedbackId, const QString &text);
    void recordRetryRequested(const QString &feedbackId, const QString &cueId);
    void runCloudReviewRequested(const QString &cueId, int revision);

public slots:
    void reload();

private:
    ConversationController *m_controller = nullptr;
    QString m_cueId;
    QLabel *m_cueHeader = nullptr;
    QListWidget *m_feedbackList = nullptr;
    QLabel *m_noteLabel = nullptr;
};

class ExportDialog : public QDialog {
    Q_OBJECT
public:
    explicit ExportDialog(ConversationController *controller, QWidget *parent = nullptr);

    ExportOptions options() const;
    QString destinationPath() const;

private:
    void updatePreview();
    ConversationController *m_controller = nullptr;
    QComboBox *m_levelCombo = nullptr;
    QCheckBox *m_zip64Check = nullptr;
    QCheckBox *m_sentMicCheck = nullptr;
    QCheckBox *m_includeLocalNotesCheck = nullptr;
    QCheckBox *m_includeSessionMdCheck = nullptr;
    QLineEdit *m_redactEdit = nullptr;
    QLineEdit *m_destEdit = nullptr;
    QLabel *m_previewLabel = nullptr;
    QListWidget *m_fileList = nullptr;
};

} // namespace OratoV2
