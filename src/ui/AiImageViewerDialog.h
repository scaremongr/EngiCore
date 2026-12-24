#ifndef AIIMAGEVIEWERDIALOG_H
#define AIIMAGEVIEWERDIALOG_H

#include "AiCoreUi_global.h"

#include <QDialog>
#include <QList>
#include <QString>

class QLabel;
class QPushButton;
class QHBoxLayout;
class QScrollArea;

struct AICOREUI_EXPORT AiGalleryImage {
    QString filePath;
    QString caption;
    QString sourceTool;
    QString sourceDwgPath;
    QString sourceLayout;
    int sourcePlotId = 0;
    QString sourceDocumentPath;
};

class AiZoomableImageCanvas;

/// Interactive Lightbox dialog for inspecting DWG renders, Visual Diff PNGs,
/// Coordination Clash plans, PDF/Word page previews, and pasted screenshots.
/// Supports wheel zoom at cursor, left-click drag panning, Fit/100%, gallery navigation,
/// copy to clipboard, save as, and external viewer launch.
class AICOREUI_EXPORT AiImageViewerDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiImageViewerDialog(const QList<AiGalleryImage> &images,
                                 int initialIndex = 0,
                                 bool darkTheme = false,
                                 QWidget *parent = nullptr);

    static void showSingleImage(const QString &filePath,
                                const QString &caption = QString(),
                                bool darkTheme = false,
                                QWidget *parent = nullptr);

    double currentZoomScale() const;

signals:
    void interactiveEditRequested(const QString &dwgPath,
                                  int plotId,
                                  const QString &layout,
                                  const QString &caption);

protected:
    void keyPressEvent(QKeyEvent *event) override;

private slots:
    void showImageAt(int index);
    void onPrevClicked();
    void onNextClicked();
    void onZoomInClicked();
    void onZoomOutClicked();
    void onZoomReset100Clicked();
    void onZoomFitClicked();
    void onCopyImageClicked();
    void onSaveAsClicked();
    void onOpenExternalClicked();
    void onRevealInFolderClicked();
    void onZoomChanged(double scale);

private:
    void rebuildFilmstrip();

    QList<AiGalleryImage> mImages;
    int mCurrentIndex = 0;
    bool mDarkTheme = false;

    AiZoomableImageCanvas *mCanvas = nullptr;
    QLabel *mTitleLabel = nullptr;
    QLabel *mMetaLabel = nullptr;
    QLabel *mZoomLabel = nullptr;
    QPushButton *mPrevBtn = nullptr;
    QPushButton *mNextBtn = nullptr;
    QPushButton *mInteractiveEditBtn = nullptr;
    QPushButton *mSaveBtn = nullptr;
    QPushButton *mOpenExtBtn = nullptr;
    QPushButton *mFolderBtn = nullptr;
    QScrollArea *mFilmstripScroll = nullptr;
    QHBoxLayout *mFilmstripLayout = nullptr;
    QList<QPushButton *> mFilmButtons;
};

#endif // AIIMAGEVIEWERDIALOG_H
