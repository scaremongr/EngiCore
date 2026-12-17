#ifndef AISECURITYAUDITWIDGET_H
#define AISECURITYAUDITWIDGET_H

#include "AiCoreUi_global.h"
#include "security/AiSecurityAuditCenter.h"

#include <QDialog>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class AiMarkdownViewerWidget;

/// Interactive Security Audit Center & Markdown Report workspace widget (APP01).
class AICOREUI_EXPORT AiSecurityAuditWidget : public QWidget
{
    Q_OBJECT
public:
    explicit AiSecurityAuditWidget(QWidget *parent = nullptr);

    void setIncludeMaskDecryption(bool include);
    bool includeMaskDecryption() const;

    void setIncludeOutboundPreviews(bool include);
    bool includeOutboundPreviews() const;

    int eventRowCount() const;
    QString currentMarkdownReport() const;
    AiSecurityAuditFilter currentFilter() const;

    bool exportMarkdownToPath(const QString &filePath, QString *errOut = nullptr) const;
    bool exportSiemToPath(const QString &filePath, bool cefFormat, QString *errOut = nullptr) const;

public slots:
    void refreshNow();

private slots:
    void onVerifyIntegrityClicked();
    void onSaveMarkdownClicked();
    void onExportSiemClicked();
    void onOpenFolderClicked();

private:
    void buildUi();
    void populateTable(const QList<AiSecurityAuditEvent> &events);
    void updateKpiLabels(const AiSecurityAuditSummary &summary);

    QLabel *mProfileBadge = nullptr;
    QLabel *mTotalsLabel = nullptr;
    QLabel *mDlpLabel = nullptr;
    QLabel *mChainBadge = nullptr;

    QComboBox *mChannelCombo = nullptr;
    QComboBox *mOutcomeCombo = nullptr;
    QLineEdit *mSearchEdit = nullptr;
    QCheckBox *mIncludeMasksCheck = nullptr;
    QCheckBox *mIncludePreviewsCheck = nullptr;

    QTableWidget *mEventsTable = nullptr;
    AiMarkdownViewerWidget *mMarkdownViewer = nullptr;

    QString mLastMarkdownReport;
};

/// Modal wrapper around AiSecurityAuditWidget accessible from Settings & Menus.
class AICOREUI_EXPORT AiSecurityAuditDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiSecurityAuditDialog(QWidget *parent = nullptr);

    AiSecurityAuditWidget *auditWidget() const { return mWidget; }

private:
    AiSecurityAuditWidget *mWidget = nullptr;
};

#endif // AISECURITYAUDITWIDGET_H
