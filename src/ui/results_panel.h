// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "results/result_loader.h"
#include "results/result_presentation.h"
#include "results/result_summary.h"
#include "ui/editor_context.h"
#include <QCache>
#include <QMap>
#include <QTimer>
#include <QWidget>
#include <array>
#include <optional>
class QAction;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTabWidget;
class QToolButton;
namespace mf {
class SpectroscopyView;
class PropertyGeometryView;
class ResultEnergiesView;
class ResultOptimizationView;
class ResultExcitationsView;
class ResultOrbitalsView;
class ResultOverviewView;
class ResultPathView;
class ResultPropertiesView;
class ResultSurfaceView;
class ResultVibrationsView;
class ResultMeasurement;
class ElidedLabel;
class ViewControls;
class ToolbarFit;
class FrameTimeline;
class MoleculeView;
struct ResultViewerState {
    QString pendingPath;
    ResultAnimation animation = ResultAnimation::None;
    int frame = -1, mode = -1;
    double amplitude = 0;
};
// The independent result viewer, the composer of its parts: it opens files and job folders, reads them
// with the cancellable ResultLoader, keeps the result with what is chosen of it (ResultPresentation),
// owns the 3D view and dock, delegates exports to result_export.*, and composes all result tabs
// (ResultOverviewView, ResultEnergiesView, ResultOrbitalsView, ResultVibrationsView,
// ResultOptimizationView, ResultExcitationsView, ResultPathView, ResultPropertiesView,
// ResultSurfaceView, PropertyGeometryView, SpectroscopyView) plus ResultMeasurement.
class ResultsPanel : public QWidget {
    Q_OBJECT
  public:
    ResultsPanel(EditorContext &editorContext, UiServices &uiContext, WorkspaceActions &workspace,
                 QWidget *parent = nullptr);
    ~ResultsPanel() override;
    void openFile(const QString &path);
    void openDirectory(const QString &path);
    void combineCubes(const QVector<CubeTerm> &terms, const QString &output);
    void cancelLoad();
    bool loading() const {
        return loader.active();
    }
    const ResultData &result() const {
        return data;
    }
    void saveGeometry(const QString &path) const;
    void applyStructure();
    void prepareRecalculation(const QString &task = {});
    QString briefSummary() const;
    QString message() const;
    void applyChromeStyle();
    ResultViewerState viewerState() const;
    void reloadResult();
    void selectFrame(int index);
    void selectMode(int index, std::optional<double> amplitude = {}, bool play = false);
    void selectOrbital(int index);
    void playTrajectory();
    void stopAnimation();
    const Document &displayedGeometry() const;
  signals:
    void loaded();
    void loadFailed(QString message);
    void recalculationRequested(const QString &directory, const Document &geometry, const QString &task);

  private:
    EditorContext &editorContext;
    UiServices &uiContext;
    WorkspaceActions &workspace;
    ResultData data;
    ResultLoader loader;
    struct ActiveLoad {
        bool reuseOrbital = false;
        bool sameSource = false;
        bool animation = false;
    } activeLoad;
    QTimer animation;
    ResultPresentation presentation;
    QString folder;
    QString cachedJobMolden;
    struct PendingOrbital {
        QString path, spin;
        int number = 0;
    } pendingOrbital;
    struct OrbitalSurface {
        QVector<SurfaceTriangle> triangles;
        std::array<int, 3> grid;
        double minimum, maximum;
        QString normalization;
        QStringList warnings;
    };
    QCache<QString, OrbitalSurface> orbitalCache{64 * 1024 * 1024};
    QString orbitalCacheSource;
    // The bar above: the job folder, the file, its kind and outcome, and the actions on it.
    QFrame *resultBar = nullptr;
    QLabel *jobIcon = nullptr, *emptyHint = nullptr, *formatChip = nullptr, *outcomeChip = nullptr;
    ElidedLabel *jobLabel = nullptr, *logName = nullptr;
    QComboBox *files = nullptr;
    QPushButton *cancel = nullptr, *reload = nullptr, *applyGeometry = nullptr, *compareGeometry = nullptr,
                *recalculate = nullptr;
    QToolButton *openButton = nullptr, *exportButton = nullptr;
    QAction *saveXyz = nullptr, *savePng = nullptr, *saveFrames = nullptr, *saveBundle = nullptr;
    // The 3D view with its overlays: what is shown, the view controls and the measurement.
    MoleculeView *view = nullptr;
    QFrame *contextChip = nullptr;
    ResultMeasurement *measurement = nullptr;
    ViewControls *viewControlsFrame = nullptr;
    QFrame *dockFrame = nullptr;
    QString summary;
    ToolbarFit *barFit = nullptr;
    QLabel *contextTitle = nullptr, *contextDetail = nullptr;
    QList<QWidget *> viewControls;
    // Under the view, for what it shows: the structure list, the orbitals or the vibration.
    QStackedWidget *dock = nullptr;
    FrameTimeline *timeline = nullptr;
    QSpinBox *frame = nullptr;
    QLabel *frameEnergy = nullptr, *orbitalPosition = nullptr, *modeLabel = nullptr;
    QPushButton *firstFrame = nullptr, *lastFrame = nullptr, *playFrames = nullptr, *playMode = nullptr,
                *closeMode = nullptr, *homo = nullptr, *lumo = nullptr;
    std::array<QPushButton *, 6> orbitalNavigation{};
    QDoubleSpinBox *amplitude = nullptr;
    QCheckBox *arrows = nullptr;
    QToolButton *modeExport = nullptr;
    QAction *saveModeImages = nullptr, *saveModeTrajectory = nullptr;
    // The details: an outcome banner over the tabs with data.
    enum class ResultTab {
        Overview,
        Energies,
        Orbitals,
        Vibrations,
        Optimization,
        Excitations,
        Path,
        Properties,
        Surface,
        Log,
        PropertyGeometry,
        Spectroscopy
    };
    QFrame *banner = nullptr;
    QLabel *bannerIcon = nullptr, *bannerTitle = nullptr, *bannerText = nullptr;
    QTabWidget *details = nullptr;
    QMap<ResultTab, QWidget *> tabPages;
    QPlainTextEdit *status = nullptr, *log = nullptr;
    ResultOverviewView *overviewView = nullptr;
    ResultEnergiesView *energiesView = nullptr;
    ResultOrbitalsView *orbitalsView = nullptr;
    ResultVibrationsView *vibrationsView = nullptr;
    ResultOptimizationView *optimizationView = nullptr;
    ResultExcitationsView *excitationsView = nullptr;
    ResultPathView *pathView = nullptr;
    ResultPropertiesView *propertiesView = nullptr;
    ResultSurfaceView *surfaceView = nullptr;
    SpectroscopyView *spectroscopy = nullptr;
    PropertyGeometryView *propertyGeometry = nullptr;
    int orbitalLoad = -1;
    QVector<double> frameEnergies;
    QMap<QString, QStringList> animationFrames;
    bool animationSource = false;

    QWidget *buildBar();
    QWidget *buildViewCard();
    QWidget *buildDock();
    QWidget *buildDetails();
    void buildTabs();
    QWidget *buildLogTab();
    void connectActions();
    void fillFiles(const QString &selected);
    void openEntry(const QString &entry);
    QString jobMolden() const;
    void openOrbitalShape(int logOrbital);
    void startLoad(const QString &path, double iso, int channel, int orbital = -1,
                   const QString &normalization = "auto", int divisions = 40, bool reuseOrbital = false,
                   bool animation = false, bool reread = false, const QVector<CubeTerm> &combine = {});
    void onLoaderFinished(ResultData next, const QString &stamp);
    void showCombineDialog();
    void renderOrbital(int orbital);
    void cacheOrbital();
    void display(bool orbitalOnly = false);
    void updateTabs();
    void showOverview();
    void showOutcome();
    void showPresentation();
    void showGeometry(bool animationTick = false);
    int tabIndex(ResultTab tab) const;
    void openTransitionOrbital(const QString &spin, int number);
    void showArrows();
    void showContext();
    void exportMode(bool images);
    void exportImage();
    void exportFrames();
    void updateActions();
    void error(const QString &message);
};
} // namespace mf
