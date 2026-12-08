// SPDX-License-Identifier: GPL-2.0-or-later
#include "editing/chemistry.h"
#include "editing/peptide.h"
#include "foundation/files.h"
#include "gzip.h"
#include "io/babel_io.h"
#include "io/crystal.h"
#include "io/mmcif.h"
#include "io/structure_io.h"
#include "model/geometry.h"
#include "nwchem/nwchem_geometry.h"
#include "ui/coordinates_panel.h"
#include "ui/main_window.h"
#include "ui/pdb_download.h"
#include "ui/pubchem.h"
#include "ui/structure_import.h"
#include <QtTest>
#include <QtWidgets>
#include <atomic>
#include <numeric>
#include <thread>
using namespace mf;
// Older Qt6 versions only accept integer positions for drag-enter events (as in McpGui).
using DragPosition =
    std::conditional_t<std::is_constructible_v<QDragEnterEvent, QPointF, Qt::DropActions, const QMimeData *,
                                               Qt::MouseButtons, Qt::KeyboardModifiers>,
                       QPointF, QPoint>;

class CoordinatesTest : public QObject {
    Q_OBJECT
    QTemporaryDir settingsDir;
    static Document water() {
        auto d = Document::fromXyz("3\nwater\nO 0 0 0\nH 0.758 0 0.504\nH -0.758 0 0.504\n");
        d.setEnvelopeEntry("result_reference", QJsonObject{{"path", "existing-result.out"}});
        return d;
    }
    static QTableView *table(MainWindow &w) {
        return w.findChild<QTableView *>("coordinateTable");
    }
    // A cell of the coordinate table, read and edited through the table's model as the view does.
    struct Cell {
        QTableView *view;
        QModelIndex index;
        const Cell *operator->() const {
            return this;
        }
        QString text() const {
            return index.data().toString();
        }
        void setText(const QString &text) const {
            view->model()->setData(index, text);
        }
        Qt::CheckState checkState() const {
            return Qt::CheckState(index.data(Qt::CheckStateRole).toInt());
        }
        void setCheckState(Qt::CheckState state) const {
            view->model()->setData(index, state, Qt::CheckStateRole);
        }
        Qt::ItemFlags flags() const {
            return index.flags();
        }
        QVariant data(int role) const {
            return index.data(role);
        }
        bool isSelected() const {
            return view->selectionModel()->isSelected(index);
        }
    };
    static Cell item(QTableView *t, int row, int column) {
        return {t, t->model()->index(row, column)};
    }
    static QAbstractButton *button(MainWindow &w, const char *name) {
        return w.findChild<QAbstractButton *>(name);
    }
    // The commands of the table's menus ("構造", "書き出し").
    static QAction *action(MainWindow &w, const char *name) {
        return w.findChild<QAction *>(name);
    }
  private slots:
    void initTestCase() {
        QVERIFY(settingsDir.isValid());
        qputenv("XDG_CONFIG_HOME", settingsDir.path().toUtf8());
        qputenv("XDG_DATA_HOME", settingsDir.filePath("data").toUtf8());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                           settingsDir.path()); // MolForma uses NativeFormat.
    }
    void multiFrameImport_data() {
        QTest::addColumn<bool>("replace");
        QTest::addColumn<QString>("choice");
        for (bool replace : {false, true})
            for (const auto &choice : {"last", "first", "cancel", "stale"})
                QTest::newRow(qPrintable(QString("%1-%2").arg(replace).arg(choice)))
                    << replace << QString(choice);
    }
    void sharedPdbImportChoices_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("text");
        QTest::newRow("pdb")
            << "models.pdb"
            << QByteArray("MODEL        2\n"
                          "ATOM      1  CA AALA A   1       0.000   0.000   0.000  0.60 20.00           C\n"
                          "ENDMDL\nMODEL        7\n"
                          "ATOM      1  CA BALA A   1       1.000   0.000   0.000  0.40 20.00           C\n"
                          "ENDMDL\n");
        const QByteArray mmcif("data_MODELS\nloop_\n_atom_site.group_PDB\n_atom_site.id\n"
                               "_atom_site.type_symbol\n_atom_site.label_atom_id\n_atom_site.label_alt_id\n"
                               "_atom_site.label_comp_id\n_atom_site.auth_asym_id\n_atom_site.auth_seq_id\n"
                               "_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
                               "_atom_site.occupancy\n_atom_site.pdbx_PDB_model_num\n"
                               "ATOM 1 C CA A ALA A 1 0.000 0.000 0.000 0.60 2\n"
                               "ATOM 2 C CA B ALA A 1 1.000 0.000 0.000 0.40 7\n");
        QTest::newRow("mmcif") << "models.cif" << mmcif;
        QTest::newRow("mmcif.gz") << "models.cif.gz" << gzip(mmcif); // As the PDB hands it out.
    }
    void sharedPdbImportChoices() {
        QFETCH(QString, name);
        QFETCH(QByteArray, text);
        QTemporaryDir dir;
        const auto path = dir.filePath(name);
        writeFile(path, text);
        QWidget parent;
        QTimer choose;
        int prompts = 0;
        connect(&choose, &QTimer::timeout, &parent, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            // One dialog for both: no chains or kinds to choose in this entry.
            QVERIFY(!dialog->findChild<QListWidget *>("importChains"));
            QVERIFY(!dialog->findChild<QCheckBox *>("importWater"));
            dialog->findChild<QComboBox *>("importModel")->setCurrentIndex(1);
            dialog->findChild<QComboBox *>("importAltloc")->setEditText("B");
            ++prompts;
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        choose.start(0);
        const auto options = chooseStructureImport(&parent, path);
        choose.stop();
        QVERIFY(options);
        QCOMPARE(prompts, 1);
        QCOMPARE(options->selection.model, 7);
        QCOMPARE(options->selection.altloc, QString("B"));
        QTimer::singleShot(0, &parent, [] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        QVERIFY(!chooseStructureImport(&parent, path));
    }
    // Chains and kinds of residues are chosen in the same dialog; something must be left to read.
    void importChainsAndComponents() {
        QTemporaryDir dir;
        const auto path = dir.filePath("chains.pdb");
        writeFile(path, "ATOM      1  CA  GLY A   1       0.000   0.000   0.000  1.00  0.00           C\n"
                        "ATOM      2  CA  GLY B   1       0.000   5.000   0.000  1.00  0.00           C\n"
                        "HETATM    3  O   HOH A 201       9.000   9.000   9.000  1.00  0.00           O\n");
        QWidget parent;
        bool okWithoutChains = true;
        QTimer::singleShot(0, &parent, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            QVERIFY(!dialog->findChild<QComboBox *>("importModel"));
            QVERIFY(!dialog->findChild<QCheckBox *>("importLigands")); // The entry has none.
            auto *chains = dialog->findChild<QListWidget *>("importChains");
            QCOMPARE(chains->count(), 2);
            auto *ok = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
            chains->item(0)->setCheckState(Qt::Unchecked);
            chains->item(1)->setCheckState(Qt::Unchecked);
            okWithoutChains = ok->isEnabled();
            chains->item(0)->setCheckState(Qt::Checked);
            dialog->findChild<QCheckBox *>("importWater")->setChecked(false);
            ok->click();
        });
        const auto options = chooseStructureImport(&parent, path);
        QVERIFY(!okWithoutChains);
        QVERIFY(options);
        QCOMPARE(options->selection.chains, QStringList{"A"});
        QVERIFY(options->selection.polymer && options->selection.ligands && !options->selection.water);
        QCOMPARE(importStructure(path, options->selection).atomCount(), 1);
        // Without asking, as a screenshot from the command line reads: all of it.
        const auto quiet = chooseStructureImport(&parent, path, false);
        QVERIFY(quiet && quiet->selection.chains.isEmpty() && quiet->selection.water);
        // An entry without a choice opens without asking.
        const auto single = dir.filePath("single.pdb");
        writeFile(single, "ATOM      1  CA  GLY A   1       0.000   0.000   0.000  1.00  0.00           C\n");
        QVERIFY(chooseStructureImport(&parent, single));
    }
    // The entry read for the choice is the one the structure is read from: the largest entries of the PDB
    // take seconds to read.
    void importReadsTheEntryOnce() {
        QTemporaryDir dir;
        const auto path = dir.filePath("entry.cif");
        writeFile(path, "data_ENTRY\nloop_\n_atom_site.group_PDB\n_atom_site.id\n_atom_site.type_symbol\n"
                        "_atom_site.label_atom_id\n_atom_site.label_comp_id\n_atom_site.auth_asym_id\n"
                        "_atom_site.auth_seq_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
                        "ATOM 1 C CA GLY A 1 0 0 0\nATOM 2 C CA GLY B 1 0 5 0\n");
        QWidget parent;
        const auto options = chooseStructureImport(&parent, path, false);
        QVERIFY(options && options->mmcif);
        writeFile(path, "data_ENTRY\n"); // Changed after the choice: not read again.
        const auto imported = importChosenStructure(path, *options);
        QCOMPARE(imported.document.atomCount(), 2);
        QCOMPARE(imported.document.data()["metadata"].toObject()["source_file"].toString(), path);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, importStructure(path));
    }
    // Opening an entry names the atoms of unknown elements it leaves out; a screenshot, with nobody to close
    // the message, does not wait for one.
    void openingUnknownElementsShowsThem() {
        QTemporaryDir dir;
        const auto path = dir.filePath("unx.pdb");
        writeFile(path, "HETATM    1 ZN    ZN A 101       0.000   0.000   0.000  1.00  0.00          ZN\n"
                        "HETATM    2 UNK  UNX A1005       5.000   0.000   0.000  1.00  0.00           X\n");
        QString shown;
        const auto answer = [&shown](QObject *context) {
            shown.clear();
            QTimer::singleShot(0, context, [&shown] {
                if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                    shown = box->text();
                    box->accept();
                }
            });
        };
        for (const bool ask : {true, false}) {
            MainWindow w;
            answer(&w);
            w.loadPath(path, ask);
            QCOMPARE(shown.contains("UNX A 1005 の原子 UNK"), ask);
            QCOMPARE(w.document().atomCount(), 1);
        }
        // The coordinate table's replacement too (and a fragment or the structure compared with, read alike).
        MainWindow w;
        w.loadDocument(water());
        answer(&w);
        w.findChild<CoordinatesPanel *>()->importPath(path);
        QVERIFY(shown.contains("UNX A 1005 の原子 UNK"));
        QVERIFY(w.hasCandidate());
        QCOMPARE(w.candidate()->atomCount(), 1);
        // What an NWChem input holds that is not taken over is said only where its calculation is.
        QWidget parent;
        const auto nw = dir.filePath("input.nw");
        for (const bool calculation : {true, false}) {
            answer(&parent);
            showImportNotes(&parent, nw, {"scf"}, calculation);
            QCOMPARE(shown.contains("scf"), calculation);
        }
    }
    // An entry of more atoms than MolForma opens (a virus capsid) starts with the chains from the top that it
    // opens, shows the atoms chosen and takes no more.
    void importChainsOfLargeEntries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("large.cif");
        QByteArray text =
            "data_LARGE\nloop_\n_atom_site.group_PDB\n_atom_site.id\n_atom_site.type_symbol\n"
            "_atom_site.label_atom_id\n_atom_site.label_comp_id\n_atom_site.auth_asym_id\n"
            "_atom_site.auth_seq_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n";
        // Chains A and B of half the limit each, and C of one atom more.
        const int half = MacromoleculeAtomLimit / 2;
        for (int i = 0; i <= MacromoleculeAtomLimit; ++i)
            text += "ATOM " + QByteArray::number(i + 1) + " C CA GLY " +
                    (i < half       ? "A"
                     : i < 2 * half ? "B"
                                    : "C") +
                    ' ' + QByteArray::number(i + 1) + " 0 0 0\n";
        writeFile(path, text);
        QWidget parent;
        QList<Qt::CheckState> states;
        QString over;
        bool okOver = true;
        // After the reading, which a slow computer may show in its own dialog.
        std::function<void()> answer = [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            if (dialog->objectName() == "structureReadingDialog") {
                QTimer::singleShot(10, &parent, answer);
                return;
            }
            auto *chains = dialog->findChild<QListWidget *>("importChains");
            auto *atoms = dialog->findChild<QLabel *>("importAtoms");
            auto *ok = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
            for (int i = 0; i < chains->count(); ++i)
                states << chains->item(i)->checkState();
            chains->item(2)->setCheckState(Qt::Checked);
            over = atoms->text();
            okOver = ok->isEnabled();
            chains->item(0)->setCheckState(Qt::Unchecked);
            ok->click();
        };
        QTimer::singleShot(0, &parent, answer);
        const auto options = chooseStructureImport(&parent, path);
        QCOMPARE(states, (QList<Qt::CheckState>{Qt::Checked, Qt::Checked, Qt::Unchecked}));
        QVERIFY(over.contains(QString::number(MacromoleculeAtomLimit + 1)));
        QVERIFY(!okOver);
        QVERIFY(options);
        QCOMPARE(options->selection.chains, (QStringList{"B", "C"}));
        // Without asking, as a screenshot from the command line reads: all of it, which does not open.
        const auto quiet = chooseStructureImport(&parent, path, false);
        QVERIFY(quiet);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, importStructure(path, quiet->selection));
    }
    // Files are read for the choice on another thread: what takes a moment returns without a dialog, longer
    // reading shows one while the window's events go on, which stops waiting for it at once, and errors come
    // through.
    void readingInBackground() {
        using namespace std::chrono_literals;
        QWidget parent;
        bool read = false;
        QVERIFY(readInBackground(&parent, "small.xyz", [&read] { read = true; }));
        QVERIFY(read);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 readInBackground(&parent, "broken.pdb", [] { fail("broken"); }));
        // Work that goes on until the test lets it end.
        const auto slow = [](std::shared_ptr<std::atomic_bool> end) {
            return [end] {
                while (!*end)
                    std::this_thread::sleep_for(10ms);
            };
        };
        auto end = std::make_shared<std::atomic_bool>(false);
        QString shown;
        QTimer::singleShot(0, &parent, [&] {
            auto *dialog = qobject_cast<QProgressDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            shown = dialog->objectName() + ": " + dialog->labelText();
            dialog->findChild<QPushButton *>()->click();
        });
        QVERIFY(!readInBackground(&parent, "large.cif", slow(end)));
        QCOMPARE(shown, QString("structureReadingDialog: large.cif を読み込んでいます…"));
        *end = true;
        // Work that ends while the dialog shows closes it.
        end = std::make_shared<std::atomic_bool>(false);
        QTimer::singleShot(0, &parent, [end] { *end = true; });
        QVERIFY(readInBackground(&parent, "large.cif", slow(end)));
        QVERIFY(!QApplication::activeModalWidget());
    }
    // PDB entries download by their ID into a folder; read here from files, without the network.
    // Small-molecule crystal structures: the asymmetric unit, the symmetry operations and the cell make whole
    // molecules, across the cell's edges.
    static QByteArray crystal(const QString &cell, const QStringList &operations, const QString &atoms,
                              bool groups = false) {
        QString text = "data_test\n_chemical_formula_sum 'test'\n_space_group_name_H-M_alt 'P 1'\n" + cell +
                       "loop_\n_space_group_symop_operation_xyz\n";
        for (const auto &op : operations)
            text += "'" + op + "'\n";
        text +=
            QString(
                "loop_\n_atom_site_label\n_atom_site_type_symbol\n_atom_site_fract_x\n_atom_site_fract_y\n"
                "_atom_site_fract_z\n_atom_site_occupancy\n") +
            (groups ? "_atom_site_disorder_group\n" : "") + atoms;
        return text.toUtf8();
    }
    static double nearest(const Document &d, int i) {
        double best = 1e9;
        for (int j = 0; j < d.atomCount(); ++j)
            if (j != i)
                best = std::min(best, (d.atomAt(j).position - d.atomAt(i).position).norm());
        return best;
    }
    void crystalStructures() {
        // Operations as files write them.
        auto op = crystalOperation("-x+1/2, 1/2+y, -z");
        QCOMPARE(op.first, Mat(Vec(-1, 1, -1).asDiagonal()));
        QCOMPARE(op.second, Vec(.5, .5, 0));
        op = crystalOperation("x-y,x,z+0.25");
        QCOMPARE(op.first.row(0), Eigen::RowVector3d(1, -1, 0));
        QCOMPARE(op.second.z(), .25);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, crystalOperation("x,y"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, crystalOperation("x,y,w"));
        const QString cubic = "_cell_length_a 10.000(2)\n_cell_length_b 10\n_cell_length_c 10\n"
                              "_cell_angle_alpha 90\n_cell_angle_beta 90\n_cell_angle_gamma 90\n";
        // Ethane on an inversion center at the origin: half of it is the asymmetric unit, and the other
        // half lies across the cell's edge.
        const auto ethane =
            crystal(cubic, {"x,y,z", "-x,-y,-z"},
                    "C1 C 0.0765 0 0 1\nH1 H 0.1150 0.1028 0 1\nH2 H 0.1150 -0.0514 0.0890 1\n"
                    "H3 H 0.1150 -0.0514 -0.0890 1\n");
        QVERIFY(crystalCif(ethane));
        auto c = readCrystal(ethane);
        QCOMPARE(c.atoms.size(), 4);
        QCOMPARE(c.a, 10.0);
        auto contents = crystalContents(c);
        QCOMPARE(contents.molecules, 1);
        QCOMPARE(contents.cellMolecules, 1);
        auto d = crystalStructure(c);
        QCOMPARE(d.formula(), QString("C2H6"));
        QCOMPARE(d.bonds().size(), 7);
        QVERIFY(std::abs((d.atomAt(0).position - d.atomAt(4).position).norm() - 1.53) < .01);
        // With a cation in a general position, the ethane on its inversion center takes two of them: a
        // formula unit, not the asymmetric unit alone.
        c = readCrystal(crystal(cubic, {"x,y,z", "-x,-y,-z"},
                                "C1 C 0.0765 0 0 1\nH1 H 0.1150 0.1028 0 1\nH2 H 0.1150 -0.0514 0.0890 1\n"
                                "H3 H 0.1150 -0.0514 -0.0890 1\nNa1 Na 0.30 0.30 0.30 1\n"));
        QCOMPARE(crystalContents(c).molecules, 3);
        QCOMPARE(crystalStructure(c).formula(), QString("C2H6Na2"));
        // So does a molecule with an atom on the inversion center itself (that atom appears once).
        c = readCrystal(crystal(cubic, {"x,y,z", "-x,-y,-z"},
                                "O1 O 0 0 0 1\nH1 H 0.0957 0 0 1\nNa1 Na 0.30 0.30 0.30 1\n"));
        QCOMPARE(crystalStructure(c).formula(), QString("H2Na2O"));
        // Water in P2(1)/c, near an edge of a monoclinic cell: one molecule, or the four of the cell.
        const QString monoclinic =
            "_cell_length_a 7\n_cell_length_b 8\n_cell_length_c 9\n_cell_angle_alpha 90\n"
            "_cell_angle_beta 100.5(1)\n_cell_angle_gamma 90\n";
        const QStringList p21c{"x,y,z", "-x,y+1/2,-z+1/2", "-x,-y,-z", "x,-y+1/2,z+1/2"};
        const auto water = crystal(
            monoclinic, p21c, "O1 O 0.99 0.30 0.20 1\nH1 H 0.1200 0.30 0.20 1\nH2 H 0.9400 0.4120 0.20 1\n");
        c = readCrystal(water);
        contents = crystalContents(c);
        QCOMPARE(contents.molecules, 1);
        QCOMPARE(contents.cellMolecules, 4);
        QCOMPARE(contents.cellAtoms, 12);
        d = crystalStructure(c);
        QCOMPARE(d.formula(), QString("H2O"));
        QCOMPARE(d.bonds().size(), 2);
        for (int i = 0; i < 3; ++i)
            QVERIFY(nearest(d, i) < 1.1); // Whole across the edge (the first H lies in the next cell).
        d = crystalStructure(c, {.cell = true});
        QCOMPARE(d.atomCount(), 12);
        QCOMPARE(d.bonds().size(), 8);
        QCOMPARE(d.data()["metadata"].toObject()["crystal"].toObject()["contents"].toString(),
                 QString("cell"));
        // Disorder: group 1 by default, both on request; a counterion comes along, next to the cation.
        const auto salt = crystal(cubic, {"x,y,z"},
                                  "N1 N 0.5 0.5 0.5 1 .\nH1 H 0.6 0.5 0.5 1 .\nH2 H 0.4667 0.5943 0.5 1 .\n"
                                  "H3 H 0.4667 0.4529 0.5816 1 .\nH4 H 0.4667 0.4529 0.4184 1 .\n"
                                  "Cl1 Cl 0.82 0.5 0.5 0.6 1\nCl2 Cl 0.82 0.55 0.5 0.4 2\n",
                                  true);
        c = readCrystal(salt);
        contents = crystalContents(c);
        QVERIFY(contents.disorder);
        QCOMPARE(contents.molecules, 2);
        d = crystalStructure(c);
        QCOMPARE(d.formula(), QString("ClH4N"));
        QVERIFY((d.atoms().back().position - d.atoms().front().position).norm() < 4);
        QCOMPARE(crystalStructure(c, {.minor = true}).atomCount(), 7);
        // The molecules of the cell are those of the document read from it: atoms are bonded at the
        // distances that bond them there (a C and an H 1.40 Å apart are not, 1.25 Å apart they are).
        for (const auto &[x, molecules] : {std::pair{"0.640", 2}, {"0.625", 1}}) {
            c = readCrystal(
                crystal(cubic, {"x,y,z"}, QString("C1 C 0.5 0.5 0.5 1\nH1 H %1 0.5 0.5 1\n").arg(x)));
            QCOMPARE(crystalContents(c).cellMolecules, molecules);
            QCOMPARE(crystalStructure(c).bonds().size(), 2 - molecules);
        }
        // The files that are not read.
        QVERIFY_THROWS_EXCEPTION(
            std::runtime_error,
            readCrystal(crystal("_cell_length_a 10\n_cell_length_b 10\n", {"x,y,z"}, "C1 C 0 0 0 1\n")));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 readCrystal(crystal(cubic, {"x,y,z"}, "Q1 Q 0 0 0 1\n")));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 crystalStructure(readCrystal(crystal(cubic, {"-x,y,z"}, "C1 C 0 0 0 1\n"))));
        // Opened as a file, with the choice of the dialog; a PDBx/mmCIF entry is still one.
        QTemporaryDir dir;
        const auto path = dir.filePath("water.cif");
        writeFile(path, water);
        QCOMPARE(importStructure(path).formula(), QString("H2O"));
        const auto options = chooseStructureImport(nullptr, path, false);
        QVERIFY(options && !options->crystal.cell);
        QCOMPARE(importStructure(path, {}, -1, {.cell = true}).atomCount(), 12);
        QCOMPARE(importStructure(path).data()["metadata"].toObject()["source_format"].toString(),
                 QString("cif"));
        writeFile(dir.filePath("water.cif.gz"), gzip(water));
        QCOMPARE(importStructure(dir.filePath("water.cif.gz")).formula(), QString("H2O"));
        MainWindow w;
        QTimer::singleShot(0, &w, [] {
            auto *dialog = QApplication::activeModalWidget();
            if (dialog && dialog->objectName() == "crystalImportDialog") {
                dialog->findChild<QRadioButton *>("crystalCell")->setChecked(true);
                QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
            }
        });
        w.loadPath(path);
        QCOMPARE(w.document().atomCount(), 12);
    }
    void pdbDownloads() {
        QCOMPARE(pdbId(" 7dmu "), QString("7DMU"));
        QCOMPARE(pdbId("PDB_00007DMU"), QString("pdb_00007dmu"));
        for (const auto *text : {"7DM", "7DMUX", "ABCD", "../x", "7DMU.cif", "pdb_7dmu", "7D U", ""})
            QVERIFY2(pdbId(text).isEmpty(), text);
        QTemporaryDir source, cache;
        const QByteArray entry =
            "data_7DMU\nloop_\n_atom_site.group_PDB\n_atom_site.id\n_atom_site.type_symbol\n"
            "_atom_site.label_atom_id\n_atom_site.label_comp_id\n_atom_site.auth_asym_id\n"
            "_atom_site.auth_seq_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
            "ATOM 1 C CA GLY A 1 0 0 0\n";
        writeFile(source.filePath("7DMU.cif.gz"), gzip(entry));
        const auto url = QUrl::fromLocalFile(source.filePath("ENTRY.cif.gz"))
                             .toString()
                             .replace("ENTRY.cif.gz", "%1.cif.gz");
        const auto folder = cache.filePath("pdb");
        QWidget parent;
        const auto path = downloadPdb(&parent, "7DMU", folder, url);
        QCOMPARE(path, QDir(folder).filePath("7DMU.cif.gz"));
        QCOMPARE(readFile(path), gzip(entry));
        QCOMPARE(importStructure(path).atomCount(), 1);
        // A missing entry fails with its ID and leaves nothing behind.
        try {
            downloadPdb(&parent, "1ABC", folder, url);
            QFAIL("downloaded a missing entry");
        } catch (const std::exception &e) {
            QVERIFY(QString::fromUtf8(e.what()).contains("1ABC"));
        }
        QCOMPARE(QDir(folder).entryList(QDir::Files), QStringList{"7DMU.cif.gz"});
        // Cancelled: nothing left either.
        PdbDownload download("7DMU", cache.filePath("cancelled"), url);
        QSignalSpy finished(&download, &PdbDownload::finished);
        download.start();
        download.cancel();
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(download.cancelled());
        QCOMPARE(finished.first().first().toString(), QString());
        QVERIFY(QDir(cache.filePath("cancelled")).entryList(QDir::Files).isEmpty());
        // In the File menu and on the "残基" page.
        MainWindow w;
        QVERIFY(w.findChild<QPushButton *>("downloadPdb"));
        const auto header = w.findChild<QToolButton *>("documentButton")->menu()->actions();
        for (const auto *name :
             {"newAction", "openAction", "downloadPdbAction", "downloadPubchemAction", "smilesAction"})
            QVERIFY2(header.contains(w.findChild<QAction *>(name)), name);
    }
    void pubchemDownloads() {
        QCOMPARE(pubchemQuery("2244")->kind, QString("cid"));
        QCOMPARE(pubchemQuery(" CID 2244 ")->value, QString("2244"));
        QCOMPARE(pubchemQuery("cid:0002244")->value, QString("2244"));
        QCOMPARE(pubchemQuery("acetylsalicylic acid")->kind, QString("name"));
        QVERIFY(!pubchemQuery("  ").has_value());
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, pubchemQuery("a\nb"));
        QTemporaryDir source, cache;
        // The source as PubChem names its records: the kind, the CID or name, 3d or 2d.
        writeFile(source.filePath("cid_2244_3d.sdf"),
                  "water\n  test\n\n  3  2  0  0  0  0  0  0  0  0999 V2000\n"
                  "    0.0000    0.0000    0.1170 O   0  0  0  0  0  0  0  0  0  0  0  0\n"
                  "    0.0000    0.7570   -0.4680 H   0  0  0  0  0  0  0  0  0  0  0  0\n"
                  "    0.0000   -0.7570   -0.4680 H   0  0  0  0  0  0  0  0  0  0  0  0\n"
                  "  1  2  1  0  0  0  0\n  1  3  1  0  0  0  0\nM  END\n$$$$\n");
        QString benzene = "benzene\n  test\n\n  6  6  0  0  0  0  0  0  0  0999 V2000\n";
        for (int i = 0; i < 6; ++i)
            benzene += QString("%1%2    0.0000 C   0  0  0  0  0  0  0  0  0  0  0  0\n")
                           .arg(1.39 * std::cos(i * M_PI / 3), 10, 'f', 4)
                           .arg(1.39 * std::sin(i * M_PI / 3), 10, 'f', 4);
        for (int i = 0; i < 6; ++i)
            benzene +=
                QString("%1%2%3  0  0  0  0\n").arg(i + 1, 3).arg((i + 1) % 6 + 1, 3).arg(i % 2 ? 1 : 2, 3);
        writeFile(source.filePath("name_benzene_2d.sdf"), (benzene + "M  END\n$$$$\n").toUtf8());
        const auto url =
            QUrl::fromLocalFile(source.filePath("X.sdf")).toString().replace("X.sdf", "%1_%2_%3.sdf");
        const auto folder = cache.filePath("pubchem");
        QWidget parent;
        auto record = downloadPubchem(&parent, *pubchemQuery("2244"), folder, url);
        QVERIFY(record.threeD);
        QCOMPARE(QFileInfo(record.path).fileName(), QString("CID_2244_3d.sdf"));
        QCOMPARE(importStructure(record.path).formula(), QString("H2O"));
        // No conformer: the 2D structure, whose SMILES makes the 3D one.
        record = downloadPubchem(&parent, *pubchemQuery("benzene"), folder, url);
        QVERIFY(!record.threeD);
        QVERIFY(QFileInfo(record.path).fileName().startsWith("benzene_") && record.path.endsWith("_2d.sdf"));
        QCOMPARE(fromSmiles(structureSmiles(record.path)).formula(), QString("C6H6"));
        try {
            downloadPubchem(&parent, *pubchemQuery("unobtainium"), folder, url);
            QFAIL("found a missing compound");
        } catch (const std::exception &e) {
            QVERIFY(QString::fromUtf8(e.what()).contains("unobtainium"));
        }
        MainWindow w;
        QVERIFY(w.findChild<QAction *>("downloadPubchemAction"));
    }
    void multiFrameImport() {
        QFETCH(bool, replace);
        QFETCH(QString, choice);
        QTemporaryDir dir;
        const auto path = dir.filePath("trajectory.xyz");
        writeFile(path, "1\nfirst\nHe 0 0 0\n1\nlast\nNe 1 0 0\n");
        MainWindow w;
        w.loadDocument(water());
        const auto before = w.document();
        bool prompted = false;
        QTimer::singleShot(0, &w, [&] {
            auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            prompted = true;
            if (choice == "cancel") {
                dialog->reject();
                return;
            }
            if (choice == "first")
                dialog->findChild<QComboBox *>()->setCurrentIndex(0);
            if (choice == "stale")
                w.edit("intervening edit", [](Document &d) { d.setCharge(1); });
            dialog->accept();
        });
        const auto load = [&] {
            if (replace)
                w.findChild<CoordinatesPanel *>()->importPath(path);
            else
                w.loadPath(path);
        };
        if (choice == "stale") {
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, load());
            QCOMPARE(w.document().charge(), 1);
            QCOMPARE(w.document().atomIds(), before.atomIds());
            QVERIFY(!w.hasCandidate());
        } else {
            load();
            if (choice == "cancel") {
                QCOMPARE(w.document().project(), before.project());
                QVERIFY(!w.hasCandidate());
                QCOMPARE(w.history()->count(), 0);
            } else if (replace) {
                QVERIFY(w.hasCandidate());
                QCOMPARE(w.document().project(), before.project());
                QCOMPARE(w.displayDocument().formula(), choice == "first" ? QString("He") : QString("Ne"));
                QCOMPARE(w.displayDocument().envelope(), before.envelope());
                QCOMPARE(w.displayDocument().charge(), before.charge());
                QCOMPARE(w.displayDocument().multiplicity(), before.multiplicity());
                w.confirmCandidate();
                w.history()->undo();
                QCOMPARE(w.document().project(), before.project());
            } else
                QCOMPARE(w.document().formula(), choice == "first" ? QString("He") : QString("Ne"));
        }
        QVERIFY(prompted);
    }
    void refreshUpdatesCellsInPlace() {
        // A refresh updates the cells of the rows there are; only another number of atoms resets them.
        MainWindow w;
        w.loadDocument(water());
        w.showCoordinateTable();
        auto *t = table(w);
        QSignalSpy resets(t->model(), &QAbstractItemModel::modelReset);
        QSignalSpy cells(t->model(), &QAbstractItemModel::dataChanged);
        item(t, 1, 1)->setText("1.5");
        QCOMPARE(w.document().atomAt(1).position.x(), 1.5);
        QCOMPARE(item(t, 1, 1)->text(), QString("1.5"));
        QCOMPARE(resets.count(), 0);
        QVERIFY(cells.count() > 0);
        w.edit("add", [](Document &d) {
            Atom a;
            a.position = Vec(3, 3, 3);
            d.addAtom(a);
        });
        QCOMPARE(t->model()->rowCount(), 4);
        QCOMPARE(resets.count(), 1);
    }
    void tabEditingUnitsUndoAndPrecision() {
        MainWindow w;
        auto d = water();
        d.setAtomPosition(d.atomAt(0).id, Vec(0.12345678901234567, -0.4321987654321987, 0.33333333333333331));
        w.loadDocument(d);
        auto *tabs = w.findChild<QTabWidget *>("workspaceTabs");
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 6);
        for (int i = 0; i < tabs->count(); ++i)
            QVERIFY(!tabs->tabText(i).contains("座標")); // The table is part of "1 分子".
        w.showCoordinateTable();
        QCOMPARE(tabs->currentIndex(), 0);
        auto *t = table(w);
        QVERIFY(w.findChild<QWidget *>("moleculeSplit")->isAncestorOf(t));
        QCOMPARE(t->model()->rowCount(), 3);
        auto *units = w.findChild<QComboBox *>("coordinateUnits");
        for (int i = 0; i < 20; ++i)
            units->setCurrentIndex(i % 2);
        QCOMPARE(w.document().toJson(), d.toJson());
        QCOMPARE(w.history()->count(), 0);
        QVERIFY(std::abs(item(t, 0, 1)->text().toDouble() - d.atomAt(0).position.x() / BohrToAngstrom) <
                1e-13);
        // Shown with six decimals; the cell (and its editor) keeps the full value.
        auto *delegate = qobject_cast<QStyledItemDelegate *>(t->itemDelegateForColumn(1));
        QVERIFY(delegate);
        QCOMPARE(delegate->displayText(item(t, 0, 1)->text(), QLocale()),
                 QString::number(d.atomAt(0).position.x() / BohrToAngstrom, 'f', 6));
        item(t, 0, 1)->setText("2");
        QCOMPARE(w.document().atomAt(0).position.x(), 2 * BohrToAngstrom);
        QCOMPARE(w.document().atomAt(0).position.y(), d.atomAt(0).position.y());
        QCOMPARE(w.document().atomAt(0).position.z(), d.atomAt(0).position.z());
        QCOMPARE(w.document().atomAt(0).id, d.atomAt(0).id);
        QCOMPARE(w.document().bonds().size(), d.bonds().size());
        QCOMPARE(w.document().envelope(), d.envelope());
        QCOMPARE(w.history()->count(), 1);
        button(w, "editorUndo")->click();
        QCOMPARE(w.document().toJson(), d.toJson());
        button(w, "editorRedo")->click();
        QCOMPARE(w.document().atomAt(0).position.x(), 2 * BohrToAngstrom);
        action(w, "coordinateCopyXyz")->trigger();
        auto copied = Document::fromXyz(QApplication::clipboard()->text());
        QVERIFY(std::abs(copied.atomAt(0).position.x() - 2 * BohrToAngstrom) < 1e-9);
        // View operations never change physical geometry or add history.
        auto before = w.document().toJson();
        button(w, "viewAxisX")->click();
        button(w, "viewFit")->click();
        QCOMPARE(w.document().toJson(), before);
        QCOMPARE(w.history()->count(), 1);
    }
    void validationAndFixedAtoms() {
        MainWindow w;
        auto d = water();
        d.updateAtomAt(0, [](Atom &a) { a.fixed = true; });
        w.loadDocument(d);
        auto *t = table(w);
        QVERIFY(!(item(t, 0, 1)->flags() & Qt::ItemIsEditable));
        item(t, 0, 1)->setText("1"); // The model refuses the cell.
        QCOMPARE(w.document().toJson(), d.toJson());
        QCOMPARE(item(t, 0, 1)->text(), QString("0"));
        for (const auto &text : {"nan", "inf", "abc", "1e999"}) {
            item(t, 1, 1)->setText(text);
            QCOMPARE(w.document().toJson(), d.toJson());
            QVERIFY(!w.findChild<QLabel *>("coordinateMessage")->text().isEmpty());
        }
        item(t, 1, 0)->setText("Imaginary");
        QCOMPARE(w.document().toJson(), d.toJson());
        item(t, 1, 4)->setText("-3");
        QCOMPARE(w.document().toJson(), d.toJson());
        QCOMPARE(w.history()->count(), 0);
        // "原点へ" is "向きをそろえる" of "変形" with one atom, and refuses to move the fixed atom.
        w.setSelection({d.atomAt(1).id});
        QTimer::singleShot(0, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                box->accept();
        });
        button(w, "orientSelection")->click();
        QCOMPARE(w.document().toJson(), d.toJson());
        action(w, "coordinateClear")->trigger();
        QVERIFY(!w.hasCandidate());
        item(t, 0, 6)->setCheckState(Qt::Unchecked);
        QVERIFY(!w.document().atomAt(0).fixed);
        // Moving H1 to the origin translates the entire molecule rigidly.
        w.setSelection({d.atomAt(1).id});
        const double distance = measure(w.document(), {d.atomAt(0).id, d.atomAt(1).id});
        button(w, "orientSelection")->click();
        QVERIFY(w.document().atomAt(1).position.isZero(1e-14));
        QCOMPARE(measure(w.document(), {d.atomAt(0).id, d.atomAt(1).id}), distance);
        w.history()->undo();
        QCOMPARE(w.document().atomAt(1).position, d.atomAt(1).position);
    }
    void keyboardEditingAndMoleculeSelection() {
        MainWindow w;
        const auto d = water();
        w.loadDocument(d);
        w.showCoordinateTable();
        w.show();
        QTest::qWait(30);
        auto *t = table(w);
        t->setCurrentIndex(t->model()->index(1, 1));
        t->edit(t->model()->index(1, 1));
        auto *editor = t->findChild<QLineEdit *>();
        QVERIFY(editor);
        editor->selectAll();
        QTest::keyClicks(editor, "1.125");
        QTest::keyClick(editor, Qt::Key_Return);
        // QStyledItemDelegate queues Return-key commits; wait before inspecting
        // the document or destroying the editor's parent window.
        QTRY_COMPARE(w.document().atomAt(1).position.x(), 1.125);
        QCOMPARE(w.history()->count(), 1);
        // The 3D view above the table selects its rows.
        auto *v = w.canvas();
        w.setSelection({});
        v->fit();
        QTest::mouseClick(v, Qt::LeftButton, Qt::NoModifier, v->atomScreenPosition(d.atomAt(2).id).toPoint());
        QCOMPARE(w.canvas()->selection(), AtomIds{d.atomAt(2).id});
        QVERIFY(item(t, 2, 0)->isSelected());
        // Switching tabs and layouts cannot commit rounded display values.
        auto before = w.document().toJson();
        w.findChild<QTabWidget *>("workspaceTabs")->setCurrentIndex(1);
        w.findChild<QTabWidget *>("workspaceTabs")->setCurrentIndex(0);
        button(w, "moleculeLayout_table")->click();
        button(w, "moleculeLayout_both")->click();
        QCOMPARE(w.document().toJson(), before);
        // "表示 → 1 分子の並べ方" is the same choice, from any tab, and follows the segments.
        auto *tabs = w.findChild<QTabWidget *>("workspaceTabs");
        auto *layout = w.findChild<QComboBox *>("moleculeLayout");
        tabs->setCurrentIndex(1);
        action(w, "moleculeLayoutAction_table")->trigger();
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(layout->currentData().toString(), QString("table"));
        button(w, "moleculeLayout_both")->click();
        QVERIFY(action(w, "moleculeLayoutAction_both")->isChecked());
        QVERIFY(!action(w, "moleculeLayoutAction_table")->isChecked());
    }
    void paletteFoldsForTheTable() {
        MainWindow w;
        w.loadDocument(water());
        w.resize(1100, 720);
        w.show();
        auto *toggle = button(w, "paletteToggle");
        auto *palette = w.findChild<QWidget *>("paletteColumn");
        QVERIFY(toggle->isChecked() && palette->isVisible());
        toggle->click();
        QVERIFY(!palette->isVisible() && !toggle->isChecked());
        // The tools that place from the palette open it again.
        button(w, "tool_place")->click();
        QVERIFY(palette->isVisible() && toggle->isChecked());
        button(w, "tool_select")->click();
        // Beside the 3D view, the table keeps four rows even in a small window, where the bars above it
        // wrap: none of it is cut off.
        button(w, "moleculeLayout_both")->click();
        auto *split = w.findChild<QSplitter *>("moleculeSplit");
        auto *t = table(w);
        auto *toolbar = w.findChild<QWidget *>("coordinateToolbar");
        QTRY_VERIFY(split->sizes().value(1) > 0 && toolbar->height() > toolbar->minimumSizeHint().height());
        QTRY_VERIFY(t->parentWidget()->height() >= t->height());
        QVERIFY(t->viewport()->height() >= 4 * t->verticalHeader()->defaultSectionSize());
        button(w, "moleculeLayout_view")->click();
    }
    void viewKeepsRoomBesideTheTable() {
        // The table keeps four rows, and no more than its share: the page shown without atoms
        // is not part of its minimum height.
        MainWindow w;
        w.loadDocument(water());
        w.resize(1380, 900);
        w.show();
        button(w, "moleculeLayout_both")->click();
        auto *split = w.findChild<QSplitter *>("moleculeSplit");
        // The split is sized after the table is shown (queued): until then the table has no room.
        QTRY_VERIFY(split->sizes().value(1) > 0 && split->sizes().value(0) > split->sizes().value(1));
        // Measured against the table rather than in pixels, which follow the fonts of the platform.
        auto *pages = w.findChild<QWidget *>("coordinatesTab")->findChild<QStackedWidget *>();
        QVERIFY(pages && pages->count() == 2 && pages->widget(0) == table(w));
        QCOMPARE(pages->minimumSizeHint().height(), table(w)->minimumHeight());
        QVERIFY(pages->widget(1)->minimumSizeHint().height() > table(w)->minimumHeight());
        QVERIFY(table(w)->viewport()->height() >= 4 * table(w)->verticalHeader()->defaultSectionSize());
        button(w, "moleculeLayout_view")->click();
    }
    void isotopesGhostAndOverlap() {
        MainWindow w;
        auto d = water();
        w.loadDocument(d);
        auto *t = table(w);
        item(t, 1, 0)->setText("D");
        QCOMPARE(w.document().atomAt(1).isotope, 2);
        QCOMPARE(w.document().atomAt(1).element, QString("H"));
        item(t, 1, 0)->setText("C");
        QCOMPARE(w.document().atomAt(1).isotope, 0);
        item(t, 1, 4)->setText("13");
        item(t, 1, 5)->setCheckState(Qt::Checked);
        QVERIFY(w.document().atomAt(1).ghost);
        action(w, "copyNwchemGeometry")->trigger();
        QVERIFY(QApplication::clipboard()->text().contains("bqC"));
        QVERIFY(QApplication::clipboard()->text().contains("mass 13.003"));
        item(t, 1, 5)->setCheckState(Qt::Unchecked);
        QVERIFY(!w.document().atomAt(1).ghost);
        auto previous = w.document().toJson();
        int count = w.history()->count();
        item(t, 1, 1)->setText("-0.758");
        QCOMPARE(w.document().toJson(), previous);
        QCOMPARE(w.history()->count(), count);
        QCOMPARE(item(t, 1, 1)->text().toDouble(), 0.758);
    }
    void selectionCandidatesAndStableIds() {
        MainWindow w;
        auto d = water();
        w.loadDocument(d);
        w.showCoordinateTable();
        w.show();
        QTest::qWait(30);
        auto *t = table(w);
        t->selectRow(1);
        QCOMPARE(w.canvas()->selection(), AtomIds{d.atomAt(1).id});
        w.setSelection({d.atomAt(2).id, d.atomAt(0).id});
        QVERIFY(item(t, 2, 0)->isSelected());
        QVERIFY(item(t, 0, 0)->isSelected());
        QVERIFY(!item(t, 1, 0)->isSelected());
        // Deleting from the pages at the right is a candidate to confirm, shown in the table.
        w.setSelection({d.atomAt(1).id});
        button(w, "deleteSelection")->click();
        QVERIFY(w.hasCandidate());
        QCOMPARE(w.document().atomCount(), 3);
        QCOMPARE(t->model()->rowCount(), 2);
        QVERIFY(!action(w, "copyNwchemGeometry")->isEnabled());
        QVERIFY(!action(w, "coordinateImport")->isEnabled());
        QVERIFY(!button(w, "coordinateAdd")->isEnabled());
        QVERIFY(!(item(t, 0, 0)->flags() & Qt::ItemIsEditable));
        button(w, "editorUndo")->click(); // Cancels the candidate.
        QVERIFY(!w.hasCandidate());
        QCOMPARE(t->model()->rowCount(), 3);
        w.setSelection({d.atomAt(1).id});
        button(w, "deleteSelection")->click();
        w.confirmCandidate();
        QCOMPARE(w.document().atomCount(), 2);
        w.history()->undo();
        QCOMPARE(w.document().toJson(), d.toJson());
        w.edit("reorder", [](Document &d) {
            QVector<int> order(d.atomCount());
            std::iota(order.begin(), order.end(), 0);
            std::reverse(order.begin(), order.end());
            d.reorderAtoms(order);
        });
        item(t, 0, 3)->setText("2.5");
        QCOMPARE(w.document().atom(d.atomAt(2).id).position.z(), 2.5);
        QCOMPARE(w.document().atom(d.atomAt(0).id).position.z(), 0.0);
    }
    void selectionScrollsIntoTable() {
        // Atoms chosen in the 3D view bring their rows into view when none of them is shown.
        MainWindow w;
        Document d;
        for (int i = 0; i < 40; ++i)
            placeTemplate(d, findTemplate("skeleton:water"), Vec(4.0 * i, 0, 0));
        w.loadDocument(d);
        w.resize(1380, 900);
        w.show();
        button(w, "moleculeLayout_both")->click();
        QTest::qWait(30);
        auto *t = table(w);
        const auto shown = [&](int row) {
            return t->visualRect(t->model()->index(row, 0)).intersects(t->viewport()->rect());
        };
        QVERIFY(shown(0) && !shown(110));
        w.setSelection({w.document().atomAt(110).id, w.document().atomAt(111).id});
        QVERIFY(shown(110));
        const int scroll = t->verticalScrollBar()->value();
        w.setSelection({w.document().atomAt(111).id}); // Already shown: the table stays.
        QCOMPARE(t->verticalScrollBar()->value(), scroll);
    }
    void selectionShownWithTable() {
        // Chosen before the table is first shown: the rows are in view once it has its size.
        MainWindow w;
        Document d;
        for (int i = 0; i < 4; ++i)
            placeTemplate(d, findTemplate("skeleton:water"), Vec(4.0 * i, 0, 0));
        w.loadDocument(d);
        w.resize(1380, 900);
        w.show();
        button(w, "moleculeLayout_view")->click();
        QTest::qWait(30);
        w.setSelection({w.document().atomAt(11).id});
        button(w, "moleculeLayout_both")->click();
        QTest::qWait(30);
        auto *t = table(w);
        QVERIFY(t->viewport()->height() < 12 * t->rowHeight(0)); // The rows do not all fit.
        QVERIFY(t->visualRect(t->model()->index(11, 0)).intersects(t->viewport()->rect()));
    }
    void addAtomDialogAndClear() {
        MainWindow w;
        w.loadDocument(water());
        w.findChild<QComboBox *>("coordinateUnits")->setCurrentIndex(1);
        QTimer::singleShot(0, &w, [&] {
            auto *dialog = w.findChild<QDialog *>("coordinateAtomDialog");
            QVERIFY(dialog);
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(!buttons->button(QDialogButtonBox::Ok)->isEnabled());
            auto *symbol = dialog->findChild<QComboBox *>("coordinateAtomElement");
            // The common elements are buttons that choose in the list.
            auto *nitrogen = dialog->findChild<QToolButton *>("coordinateAtomQuickN");
            nitrogen->click();
            QCOMPARE(symbol->currentText(), QString("N"));
            QVERIFY(nitrogen->isChecked());
            QCOMPARE(dialog->findChild<QLabel *>("coordinateAtomName")->text(), QString("窒素"));
            symbol->setCurrentText("He");
            QVERIFY(!nitrogen->isChecked());
            for (const auto *name : {"coordinateAtomX", "coordinateAtomY", "coordinateAtomZ"})
                dialog->findChild<QLineEdit *>(name)->setText("0");
            QVERIFY(dialog->findChild<QLabel *>("coordinateAtomNearest")->text().contains("O1、0.000 Å"));
            // Exact overlap with oxygen must be rejected.
            QVERIFY(!buttons->button(QDialogButtonBox::Ok)->isEnabled());
            dialog->findChild<QLineEdit *>("coordinateAtomX")->setText("4");
            QVERIFY(buttons->button(QDialogButtonBox::Ok)->isEnabled());
            // 4 Bohr along X: nearest to the hydrogen on that side.
            QVERIFY(dialog->findChild<QLabel *>("coordinateAtomNearest")->text().contains("H2、1.449 Å"));
            buttons->button(QDialogButtonBox::Ok)->click();
        });
        // The table asks the workspace to keep the new atom in view.
        QSignalSpy fit(w.findChild<CoordinatesPanel *>(), &CoordinatesPanel::fitRequested);
        button(w, "coordinateAdd")->click();
        QCOMPARE(fit.count(), 1);
        QCOMPARE(w.document().atomCount(), 4);
        QCOMPARE(w.document().atoms().back().element, QString("He"));
        QCOMPARE(w.document().atoms().back().position.x(), 4 * BohrToAngstrom);
        QCOMPARE(w.document().bonds().size(), 2);
        QCOMPARE(w.canvas()->selection(), AtomIds{w.document().atoms().back().id});
        w.history()->undo();
        QCOMPARE(w.document().atomCount(), 3);
        action(w, "coordinateClear")->trigger();
        QVERIFY(w.hasCandidate());
        QCOMPARE(table(w)->model()->rowCount(), 0);
        w.confirmCandidate();
        QVERIFY(w.document().atoms().empty());
        QVERIFY(!action(w, "copyNwchemGeometry")->isEnabled());
        QVERIFY(!button(w, "coordinateExport")->isEnabled());
        w.history()->undo();
        QCOMPARE(w.document().atomCount(), 3);
    }
    void tableAsksItsWorkspace() {
        // The table is part of "1 分子": what it cannot do itself it asks of the workspace that
        // composes it, by signals (no detour over the window).
        MainWindow w;
        w.resize(1300, 900);
        w.show();
        const auto d = water();
        w.loadDocument(d);
        auto *panel = w.findChild<CoordinatesPanel *>();
        QVERIFY(panel);
        auto *tabs = w.findChild<QTabWidget *>("workspaceTabs");
        auto *layout = w.findChild<QComboBox *>("moleculeLayout");
        // The layout and the attribute columns are preferences: left as found for the tests that
        // follow, also when this one fails.
        auto *columns = button(w, "coordinateAttributeColumns");
        QVERIFY(!columns->isChecked());
        const auto restore = qScopeGuard([&, layoutAtFirst = layout->currentIndex()] {
            if (columns->isChecked())
                columns->click();
            layout->setCurrentIndex(layoutAtFirst);
        });
        // Showing its attribute columns shows the table: "1 分子", with the table under the 3D view.
        button(w, "moleculeLayout_view")->click();
        tabs->setCurrentIndex(1);
        QVERIFY(!panel->isVisibleTo(&w));
        QSignalSpy shown(panel, &CoordinatesPanel::tableRequested);
        panel->showAttributes();
        QCOMPARE(shown.count(), 1);
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(layout->currentData().toString(), QString("both"));
        QVERIFY(panel->isVisibleTo(&w));
        QVERIFY(!table(w)->isColumnHidden(9));
        // A layout chosen already stays.
        button(w, "moleculeLayout_table")->click();
        panel->showAttributes();
        QCOMPARE(layout->currentData().toString(), QString("table"));
        button(w, "moleculeLayout_both")->click();
        // Sorting is the workspace's edit, with its selection; one step of the history.
        QSignalSpy sorted(panel, &CoordinatesPanel::sortRequested);
        w.setSelection({d.atomAt(2).id});
        action(w, "coordinateSort_selected")->trigger();
        QCOMPARE(sorted.count(), 1);
        QCOMPARE(sorted.first().first().toString(), QString("selected"));
        QCOMPARE(w.document().atoms().front().id, d.atomAt(2).id);
        QCOMPARE(w.history()->undoText(), QString("原子を並べ替え"));
        w.history()->undo();
        action(w, "coordinateSort_element")->trigger();
        QCOMPARE(w.document().atoms().front().element, QString("H"));
        w.history()->undo();
        QCOMPARE(w.document().toJson(), d.toJson());
        // A refusal of the workspace comes back to the table, which shows it like one of its own.
        QVERIFY_THROWS_EXCEPTION(std::exception, emit panel->sortRequested("mass"));
        QCOMPARE(w.document().toJson(), d.toJson());
        // Keeping the structure in view: an atom outside the picture is brought back into it.
        auto *view = w.canvas();
        QTest::qWait(40);
        const auto far = d.atomAt(1).id;
        w.edit("far", [&](Document &x) { x.setAtomPosition(far, Vec(400, 0, 0)); });
        QTest::qWait(40);
        QVERIFY(!QRectF(view->rect()).contains(view->atomScreenPosition(far)));
        emit panel->fitRequested();
        QTest::qWait(40);
        QVERIFY(QRectF(view->rect()).contains(view->atomScreenPosition(far)));
    }
    void labelsFilterAndSelectionBar() {
        MainWindow w;
        auto d = water();
        Residue water;
        water.code = "HOH";
        water.number = 1;
        water.atoms = {{"O", d.atomAt(0).id}, {"HA", d.atomAt(1).id}, {"HB", d.atomAt(2).id}};
        d.addResidue(water);
        w.loadDocument(d);
        w.showCoordinateTable();
        auto *t = table(w);
        // Cells keep their model columns; the residue is shown beside the atom.
        auto *header = t->horizontalHeader();
        QCOMPARE(header->visualIndex(0), 1);
        QCOMPARE(header->visualIndex(7), 2);
        QCOMPARE(item(t, 1, 7)->text(), QString("HOH 1 · HA"));
        QCOMPARE(atomPlace(w.document(), d.atomAt(2).id), QString("HOH 1 · HB"));
        QVERIFY(t->isColumnHidden(8));
        auto *filter = w.findChild<QLineEdit *>("coordinateFilter");
        filter->setText("h2");
        QVERIFY(t->isRowHidden(0) && !t->isRowHidden(1) && t->isRowHidden(2));
        QVERIFY(w.findChild<QLabel *>("coordinateCount")->text().contains("表示 1"));
        filter->setText("HOH");
        QVERIFY(!t->isRowHidden(0) && !t->isRowHidden(2));
        filter->clear();
        // The selection bar shows the selection, and measures it only while the 3D view (with its
        // measurement panel) is hidden. Acting on the selection is for the pages at the right.
        w.setSelection({d.atomAt(1).id, d.atomAt(0).id});
        QCOMPARE(w.findChild<QLabel *>("coordinateSelectionTitle")->text(), QString("2 原子を選択"));
        QVERIFY(w.findChild<QLabel *>("coordinateSelectionAtom0")->text().contains("HOH 1 · HA"));
        auto *measurement = w.findChild<QLabel *>("coordinateMeasurement");
        QVERIFY(measurement->isHidden());
        button(w, "moleculeLayout_table")->click();
        QVERIFY(!measurement->isHidden());
        QCOMPARE(measurement->text(),
                 QString("距離 %1 Å").arg(measure(d, {d.atomAt(1).id, d.atomAt(0).id}), 0, 'f', 4));
        button(w, "moleculeLayout_both")->click();
        QVERIFY(measurement->isHidden());
        for (auto *name :
             {"coordinateOrigin", "coordinateFixSelection", "coordinateGhostSelection", "coordinateRemove"})
            QVERIFY(!button(w, name));
        // The pages at the right fix and ghost the selection; the table shows it.
        button(w, "fixSelectedAtoms")->click();
        QVERIFY(w.document().atomAt(0).fixed && w.document().atomAt(1).fixed &&
                !w.document().atomAt(2).fixed);
        QCOMPARE(w.history()->count(), 1);
        QVERIFY(item(t, 0, 0)->data(Qt::UserRole + 1).toBool()); // The lock in the atom cell.
        QVERIFY(!(item(t, 0, 1)->flags() & Qt::ItemIsEditable));
        button(w, "ghostSelectedAtoms")->click();
        QVERIFY(w.document().atomAt(0).ghost && w.document().atomAt(1).ghost);
        QCOMPARE(item(t, 0, 5)->checkState(), Qt::Checked);
        action(w, "copyNwchemGeometry")->trigger();
        QVERIFY(QApplication::clipboard()->text().contains("bqO"));
        button(w, "unfixSelectedAtoms")->click();
        QVERIFY(!w.document().atomAt(0).fixed && !w.document().atomAt(1).fixed);
        // "座標（1原子）" waits while the table shows the same values.
        auto *position = w.findChild<QWidget *>("moleculeCard_座標（1原子）");
        QVERIFY(position->isHidden());
        button(w, "moleculeLayout_view")->click();
        QVERIFY(!position->isHidden());
        button(w, "moleculeLayout_both")->click();
        button(w, "coordinateDeselect")->click();
        QVERIFY(w.canvas()->selection().isEmpty());
        QVERIFY(!w.findChild<QLabel *>("coordinateSelectionHint")->isHidden());
        // What is written out: the NWChem fragment or XYZ, each copied or saved from one menu.
        auto *menu = qobject_cast<QPushButton *>(button(w, "coordinateExport"))->menu();
        QCOMPARE(menu->actions().size(), 5); // Two of each, with a separator between.
        action(w, "coordinateCopyXyz")->trigger();
        QVERIFY(QApplication::clipboard()->text().startsWith("3\n"));
    }
    void attributeColumns() {
        // The atom attributes of the former "座標と原子属性の一覧" dialog are columns of the table.
        MainWindow w;
        const auto d = water();
        w.loadDocument(d);
        auto *t = table(w);
        QVERIFY(t->isColumnHidden(9) && t->isColumnHidden(10) && t->isColumnHidden(11));
        w.findChild<QAction *>("coordinateAttributesAction")->trigger();
        QCOMPARE(w.findChild<QTabWidget *>("workspaceTabs")->currentIndex(), 0);
        QVERIFY(w.findChild<QComboBox *>("moleculeLayout")->currentData() != "view");
        QVERIFY(!t->isColumnHidden(9) && !t->isColumnHidden(10) && !t->isColumnHidden(11));
        QCOMPARE(t->model()->headerData(9, Qt::Horizontal).toString(), QString("形式電荷"));
        QCOMPARE(item(t, 0, 9)->text(), QString("0"));
        item(t, 0, 9)->setText("-1");
        QCOMPARE(w.document().atomAt(0).charge, -1);
        item(t, 0, 10)->setText("1");
        QCOMPARE(w.document().atomAt(0).radical, 1);
        item(t, 1, 11)->setText(" HW1 ");
        QCOMPARE(w.document().atomAt(1).name, QString("HW1"));
        QCOMPARE(w.history()->count(), 3);
        // Invalid values are refused with a message and leave the document as it was.
        item(t, 0, 10)->setText("9");
        QCOMPARE(w.document().atomAt(0).radical, 1);
        QVERIFY(!w.findChild<QLabel *>("coordinateMessage")->isHidden());
        QCOMPARE(item(t, 0, 10)->text(), QString("1"));
        item(t, 0, 9)->setText("x");
        QCOMPARE(w.document().atomAt(0).charge, -1);
        QCOMPARE(w.history()->count(), 3);
        w.history()->undo();
        QCOMPARE(w.document().atomAt(1).name, d.atomAt(1).name);
        QCOMPARE(item(t, 1, 11)->text(), d.atomAt(1).name);
        // The columns stay as chosen (a preference of the table).
        button(w, "coordinateAttributeColumns")->click();
        QVERIFY(t->isColumnHidden(9));
    }
    void candidateChangesAndEmptyTable() {
        MainWindow w;
        const auto d = water();
        w.loadDocument(d);
        w.showCoordinateTable();
        auto *panel = w.findChild<CoordinatesPanel *>();
        auto *t = table(w);
        // Read again with an atom appended: only that atom is new.
        panel->previewStructure(
            Document::fromXyz("4\nwith helium\nO 0 0 0\nH 0.758 0 0.504\nH -0.758 0 0.504\nHe 3 0 0\n"));
        QVERIFY(w.hasCandidate());
        QVERIFY(!t->isColumnHidden(8));
        QCOMPARE(item(t, 3, 8)->text(), QString("追加"));
        QVERIFY(item(t, 0, 8)->text().isEmpty());
        QVERIFY(w.findChild<QLabel *>("candidateBannerText")->text().contains("追加 1"));
        QVERIFY(w.findChild<QLabel *>("candidateBannerText")->text().contains("削除 0"));
        QVERIFY(!w.findChild<QLabel *>("coordinateCompareNote")->text().isEmpty());
        QCOMPARE(button(w, "coordinateShowChanged")->text(), QString("変化あり 1"));
        button(w, "coordinateShowChanged")->click();
        QVERIFY(t->isRowHidden(0) && !t->isRowHidden(3));
        QVERIFY(w.findChild<QLabel *>("coordinateCount")->text().contains("候補 4 原子（今は 3）"));
        QVERIFY(!action(w, "copyNwchemGeometry")->isEnabled()); // Written out once confirmed.
        w.cancelCandidate();
        QVERIFY(t->isColumnHidden(8) && !t->isRowHidden(0));
        // A structure file dropped on the tab becomes a replacement candidate (other files go on to
        // the window, which opens them).
        QTemporaryDir dir;
        const auto path = dir.filePath("dropped.xyz");
        writeFile(path, "2\nH2\nH 0 0 0\nH 0 0 0.74\n");
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(path)});
        QDragEnterEvent enter(DragPosition(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(panel, &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(QPointF(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(panel, &drop);
        QTRY_VERIFY(w.hasCandidate());
        QCOMPARE(w.displayDocument().atomCount(), 2);
        w.cancelCandidate();
        // Without atoms the table gives way to what to do first.
        auto *empty = w.findChild<QWidget *>("coordinateEmpty");
        auto *pages = qobject_cast<QStackedWidget *>(empty->parentWidget());
        QVERIFY(pages->currentWidget() != empty);
        w.loadDocument(Document());
        QCOMPARE(pages->currentWidget(), empty);
        QVERIFY(button(w, "coordinateEmptyImport")->isEnabled());
        QVERIFY(w.findChild<QWidget *>("coordinateSelectionBar")->isHidden());
        QVERIFY(w.findChild<QLabel *>("coordinateEmptyNote")->text().contains("ドロップ"));
    }
    void importPreservesEnvelopeAndSettings() {
        MainWindow w;
        auto d = water();
        d.setCharge(1);
        d.setMultiplicity(2);
        d.setDataEntry("nwchem", QJsonObject{{"geometry_units", "bohr"}, {"future", 42}});
        w.loadDocument(d);
        auto *panel = w.findChild<CoordinatesPanel *>();
        auto imported = Document::fromXyz("2\nH2\nH 0 0 0\nH 0 0 0.74\n");
        panel->previewStructure(imported);
        QVERIFY(w.hasCandidate());
        QCOMPARE(w.document().toJson(), d.toJson());
        w.confirmCandidate();
        QCOMPARE(w.document().atomCount(), 2);
        QCOMPARE(w.document().envelope(), d.envelope());
        QCOMPARE(w.document().charge(), 1);
        QCOMPARE(w.document().multiplicity(), 2);
        QCOMPARE(w.document().data()["nwchem"], d.data()["nwchem"]);
        auto roundtrip = Document::fromProject(w.document().project());
        QCOMPARE(roundtrip.data()["nwchem"], d.data()["nwchem"]);
        QCOMPARE(roundtrip.envelope()["result_reference"], d.envelope()["result_reference"]);
        w.history()->undo();
        QCOMPARE(w.document().toJson(), d.toJson());
        w.edit("fix", [](Document &d) { d.updateAtomAt(0, [](Atom &a) { a.fixed = true; }); });
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, panel->previewStructure(imported));
        QVERIFY(!w.hasCandidate());
        QCOMPARE(w.document().atomCount(), 3);
    }
    void nwchemExportAndSettings() {
        auto d = water();
        d.updateAtomAt(1, [](Atom &a) { a.isotope = 2; });
        d.updateAtomAt(0, [](Atom &a) { a.fixed = true; });
        auto ghost = coordinateAtom("@C", {"3", "0", "0"}, "13", CoordinateUnit::Angstrom);
        ghost.charge = -1; // Formal charge must never become a nuclear charge override.
        d.addAtom(ghost);
        const auto text = nwchemGeometry(d, CoordinateUnit::Angstrom);
        QVERIFY(text.contains("geometry units angstrom nocenter noautosym noautoz angstrom_to_au"));
        QVERIFY(text.contains("mass 2.014"));
        QVERIFY(text.contains("mass 13.003"));
        QVERIFY(text.contains("bqC 3 0 0"));
        QVERIFY(text.contains("bqC library C <basis-name>"));
        QVERIFY(text.contains("constraints\n  clear\n  fix atom 1\nend"));
        QVERIFY(!text.contains("charge -1"));
        QVector<int> order(d.atomCount());
        std::iota(order.begin(), order.end(), 0);
        std::reverse(order.begin(), order.end());
        d.reorderAtoms(order);
        QVERIFY(nwchemGeometry(d, CoordinateUnit::Bohr).contains("fix atom 4"));
        MainWindow w;
        w.loadDocument(d);
        // The unit of the input is a setting of "2 計算条件"; the export menu names it.
        auto *units = w.findChild<QComboBox *>("nwchem_geometry_units");
        auto *copy = action(w, "copyNwchemGeometry");
        QCOMPARE(copy->text(), QString("NWChem座標ブロックをコピー（Å）"));
        units->setCurrentIndex(units->findData("bohr"));
        QCOMPARE(w.document().data()["nwchem"].toObject()["geometry_units"], QJsonValue("bohr"));
        QCOMPARE(copy->text(), QString("NWChem座標ブロックをコピー（Bohr）"));
        QCOMPARE(w.document().atomAt(0).position, d.atomAt(0).position);
        copy->trigger();
        const auto copied = QApplication::clipboard()->text();
        QCOMPARE(copied, nwchemGeometry(w.document(), CoordinateUnit::Bohr));
        QVERIFY(copied.contains("geometry units au"));
        w.history()->undo();
        QCOMPARE(copy->text(), QString("NWChem座標ブロックをコピー（Å）"));
        // Preserve a real input generated by the exporter for an optional engine smoke check.
        const QString artifacts = qEnvironmentVariable("MOLFORMA_COORDINATE_ARTIFACTS");
        if (!artifacts.isEmpty()) {
            QDir().mkpath(artifacts);
            w.showCoordinateTable();
            w.resize(1380, 900);
            w.show();
            QTest::qWait(40);
            button(w, "viewFit")->click();
            w.canvas()->setAngles(-20, 40, 0);
            QVERIFY(w.grab().save(artifacts + "/coordinates.png"));
            for (const auto &unit : {CoordinateUnit::Angstrom, CoordinateUnit::Bohr}) {
                QString name = unit == CoordinateUnit::Bohr ? "bohr" : "angstrom";
                QString input = "start " + name + "\n" + nwchemGeometry(d, unit) +
                                "\ncharge 0\nbasis\n * library sto-3g\n bqC library C sto-3g\nend\n"
                                "scf\n rhf\n singlet\nend\ntask scf energy\n";
                writeFile(artifacts + "/" + name + ".nw", input.toUtf8());
            }
        }
    }
};
QTEST_MAIN(CoordinatesTest)
#include "test_coordinates.moc"
