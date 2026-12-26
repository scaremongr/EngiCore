#ifndef AIOFFICESTUDIOWIDGET_H
#define AIOFFICESTUDIOWIDGET_H

#include "AiCoreUi_global.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiPdfVectorExtractor.h"
#include "documents/AiPdfVisualDiffEngine.h"
#include "documents/AiVolumeReleaseAssembler.h"
#include "documents/AiWordDiffRedlineEngine.h"

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QTabWidget;
class QTableWidget;

/// Interactive GUI studio wiring APP05 Core Office engines into AiEngineer (OFF02-OFF15, W5-3-03):
/// - Tab 0: Word model (`AiWordDocumentModel`) & Track-Changes Redline (`AiWordDiffRedlineEngine`)
/// - Tab 1: Excel local formula evaluation & targeted cell edit recalc (`AiExcelFormulaEvaluator`)
/// - Tab 2: PDF page preview, title block & 2D tables (`AiPdfDocumentReader`), Excel export,
///          Redline-Diff (`AiPdfVisualDiffEngine`), and vector PDF → DXF (`AiPdfVectorExtractor`)
/// - Tab 3: Volume PDF + manifest assembly (`AiVolumeReleaseAssembler`)
class AICOREUI_EXPORT AiOfficeStudioWidget : public QWidget
{
    Q_OBJECT
public:
    explicit AiOfficeStudioWidget(QWidget *parent = nullptr);

    void setActiveTab(int index);

    // Word / Redline
    bool inspectWordFile(const QString &docxPath, QString *errOut = nullptr);
    bool compareAndGenerateRedline(const QString &oldDocx,
                                   const QString &newDocx,
                                   const QString &outRedlineDocx,
                                   AiWordRedlineResult *resOut = nullptr);
    QString wordSummaryText() const;

    // Excel Formulas
    bool evaluateExcelFile(const QString &xlsxPath,
                           AiExcelWorkbookEvalReport *repOut = nullptr,
                           QString *errOut = nullptr);
    bool applyExcelCellEdit(const QString &xlsxPath,
                            const QString &outXlsxPath,
                            const QString &sheetName,
                            const QString &cellRef,
                            double numericValue,
                            AiExcelTargetedEditResult *resOut = nullptr);
    int excelRowCount() const;

    // PDF Pages, 2D Tables, Redline-Diff & Vector DXF (W5-3-03)
    bool loadPdfFile(const QString &pdfPath,
                     const QString &pageRange = QString(),
                     bool enableOcr = false,
                     QString *errOut = nullptr);
    bool selectPdfPageIndex(int index);
    int pdfPageCount() const { return mPdfResult.pages.size(); }
    int currentPdfPageIndex() const;
    QString pdfPageText() const;

    QImage currentPdfPagePreviewImage() const { return mPdfCurrentPageImage; }
    QJsonObject currentPdfTitleBlockFields() const;
    int currentPdfStructuredTableCount() const;
    bool exportPdfTablesToExcel(const QString &outXlsxPath, QString *errOut = nullptr);
    bool comparePdfRevisions(const QString &oldPdf,
                             const QString &newPdf,
                             const QString &outDiffPdf = QString(),
                             AiPdfDiffResult *resOut = nullptr,
                             QString *errOut = nullptr);
    bool convertPdfPageToDxf(const QString &pdfPath,
                             int pageNum,
                             double scaleDenom,
                             const QString &outDxfPath,
                             AiPdfVectorPage *pageOut = nullptr,
                             QString *errOut = nullptr);
    const AiPdfDiffResult &lastPdfDiffResult() const { return mPdfDiffResult; }
    QImage currentPdfRedlineImage() const { return mPdfCurrentRedlineImage; }
    int pdfDiffChangedSheetCount() const;
    QString pdfDiffSummaryText() const;

    // Volume Release
    void addVolumeFile(const QString &filePath,
                       const QString &sectionCode = QString(),
                       const QString &title = QString());
    bool assembleVolumeRelease(const QString &volumeCode,
                               const QString &projectName,
                               const QString &outputDir,
                               const QString &baseName,
                               AiVolumeReleaseResult *resOut = nullptr);
    QString volumeSummaryText() const;

private slots:
    void onWordInspectClicked();
    void onWordRedlineClicked();
    void onExcelEvaluateClicked();
    void onExcelApplyEditClicked();
    void onPdfReadClicked();
    void onPdfPrevPageClicked();
    void onPdfNextPageClicked();
    void onPdfPageRowChanged(int row);
    void onPdfTableSelectionChanged(int index);
    void onPdfExportTablesClicked();
    void onPdfConvertToDxfClicked();
    void onPdfCompareRevisionsClicked();
    void onPdfDiffRowChanged(int row);
    void onVolumeAddFilesClicked();
    void onVolumeRemoveSelectedClicked();
    void onVolumeAssembleClicked();

private:
    void buildUi();
    QWidget *buildWordTab(QWidget *parent);
    QWidget *buildExcelTab(QWidget *parent);
    QWidget *buildPdfTab(QWidget *parent);
    QWidget *buildVolumeTab(QWidget *parent);
    void renderCurrentPdfPagePreview(int pageNumber1Based);
    void populatePdfTitleBlockAndTables(const AiPdfPageContent &pg);

    QTabWidget *mTabs = nullptr;

    // Tab 0: Word
    QLineEdit *mWordOldEdit = nullptr;
    QLineEdit *mWordNewEdit = nullptr;
    QLineEdit *mWordRedlineOutEdit = nullptr;
    QPlainTextEdit *mWordSummaryView = nullptr;

    // Tab 1: Excel
    QLineEdit *mExcelPathEdit = nullptr;
    QTableWidget *mExcelTable = nullptr;
    QLineEdit *mExcelSheetEdit = nullptr;
    QLineEdit *mExcelCellEdit = nullptr;
    QLineEdit *mExcelValueEdit = nullptr;
    QLineEdit *mExcelOutPathEdit = nullptr;
    QLabel *mExcelStatusLabel = nullptr;

    // Tab 2: PDF
    QLineEdit *mPdfPathEdit = nullptr;
    QLineEdit *mPdfRangeEdit = nullptr;
    QCheckBox *mPdfOcrCheck = nullptr;
    QLineEdit *mPdfDxfScaleEdit = nullptr;
    QLabel *mPdfToolsStatusLabel = nullptr;
    QLabel *mPdfPageLabel = nullptr;
    QPushButton *mPdfPrevBtn = nullptr;
    QPushButton *mPdfNextBtn = nullptr;
    QListWidget *mPdfPageList = nullptr;
    QTabWidget *mPdfDetailTabs = nullptr;
    QScrollArea *mPdfPreviewScroll = nullptr;
    QLabel *mPdfPreviewImageLabel = nullptr;
    QTableWidget *mPdfTitleBlockTable = nullptr;
    QPlainTextEdit *mPdfPageTextView = nullptr;
    QComboBox *mPdfTableSelector = nullptr;
    QTableWidget *mPdfTablesWidget = nullptr;
    QLineEdit *mPdfDiffOldEdit = nullptr;
    QLineEdit *mPdfDiffNewEdit = nullptr;
    QLineEdit *mPdfDiffOutEdit = nullptr;
    QListWidget *mPdfDiffList = nullptr;
    QLabel *mPdfRedlinePreviewLabel = nullptr;
    QPlainTextEdit *mPdfDiffDetailsView = nullptr;
    AiPdfReadResult mPdfResult;
    QImage mPdfCurrentPageImage;
    AiPdfDiffResult mPdfDiffResult;
    QList<int> mPdfDiffPageIndices;
    QList<QImage> mPdfDiffImages;
    QImage mPdfCurrentRedlineImage;

    // Tab 3: Volume Release
    QLineEdit *mVolCodeEdit = nullptr;
    QLineEdit *mVolProjectEdit = nullptr;
    QLineEdit *mVolOutDirEdit = nullptr;
    QLineEdit *mVolBaseNameEdit = nullptr;
    QTableWidget *mVolEntriesTable = nullptr;
    QPlainTextEdit *mVolSummaryView = nullptr;
};

#endif // AIOFFICESTUDIOWIDGET_H
