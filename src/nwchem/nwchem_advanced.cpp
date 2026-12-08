// SPDX-License-Identifier: GPL-2.0-or-later
#include "nwchem/nwchem_advanced.h"
#include "foundation/i18n.h"
#include "model/numbers.h"
#include "nwchem/nwchem_config.h"
#include "nwchem/nwchem_deck.h"
#include "nwchem/nwchem_output.h"
#include <QHash>
#include <QJsonDocument>
#include <QLocale>
#include <QRegularExpression>
#include <algorithm>
#include <array>
#include <cmath>

namespace mf {
namespace {
// The calculations that the options of a group take part in, unless an option narrows them.
NwchemScope groupScope(const QString &group) {
    return group == "scf"           ? NwchemScope::ReferenceScf
           : group == "dft"         ? NwchemScope::Dft
           : group == "correlation" ? NwchemScope::Correlation
           : group == "driver"      ? NwchemScope::Driver
           : group == "frequency"   ? NwchemScope::Frequency
           : group == "cosmo"       ? NwchemScope::Cosmo
                                    : NwchemScope::Always;
}
AdvancedOption option(QString key, QString group, QString label, QString keyword, QString help,
                      QString defaults, AdvancedKind kind, double minimum = 0, double maximum = 0,
                      QVector<NwchemChoice> choices = {}) {
    AdvancedOption o;
    o.key = key;
    o.group = group;
    o.label = label;
    o.keyword = keyword;
    o.help = help;
    o.defaultText = defaults;
    o.kind = kind;
    o.minimum = minimum;
    o.maximum = maximum;
    o.choices = choices;
    o.scope = groupScope(group);
    return o;
}
AdvancedOption numeric(QString key, QString group, QString label, QString keyword, QString help,
                       QString defaults, double minimum, double maximum, bool integer = false) {
    return option(key, group, label, keyword, help, defaults,
                  integer ? AdvancedKind::Integer : AdvancedKind::Real, minimum, maximum);
}
AdvancedOption choice(QString key, QString group, QString label, QString keyword, QString help,
                      QVector<NwchemChoice> values, QString defaults = QT_TR_NOOP("NWChem既定")) {
    return option(key, group, label, keyword, help, defaults, AdvancedKind::Choice, 0, 0, values);
}
AdvancedOption flag(QString key, QString group, QString label, QString keyword, QString help) {
    return option(key, group, label, keyword, help, QT_TR_NOOP("オフ（指定なし）"), AdvancedKind::Flag);
}
AdvancedOption path(QString key, QString label, QString keyword, QString help) {
    return option(key, "files", label, keyword, help, QT_TR_NOOP("指定なし"), AdvancedKind::Path);
}
// Narrows an option to the calculations of scope.
AdvancedOption within(NwchemScope scope, AdvancedOption option) {
    option.scope = scope;
    return option;
}
// An option that needs other advanced values: used while condition holds, as text says.
AdvancedOption when(bool (*condition)(const QJsonObject &), const char *text, AdvancedOption option) {
    option.condition = condition;
    option.scopeText = text;
    return option;
}
// Written by the input block that owns the option rather than as "keyword value".
AdvancedOption owned(AdvancedOption option) {
    option.written = false;
    return option;
}
bool cubeOutput(const QJsonObject &a) {
    return a["cube_output"].toBool();
}
bool cubeOrbital(const QJsonObject &a) {
    return cubeOutput(a) && a["cube_type"] == "orbital";
}
bool cubeExcited(const QJsonObject &a) {
    return cubeOutput(a) && nwchemCubeExcited(a["cube_type"].toString());
}
bool blankAxis(const QJsonObject &a) {
    return cubeOutput(a) && (!a.contains("cube_x") || !a.contains("cube_y") || !a.contains("cube_z"));
}
QString number(double value) {
    // Integer directives (iterations, scratchdisk, freeze, ...) reject exponent notation.
    if (std::isfinite(value) && std::floor(value) == value && std::abs(value) <= 1000000)
        return QString::number(value, 'f', 0);
    return QString::number(value, 'g', QLocale::FloatingPointShortest);
}
bool realNumber(const QString &text, double &number) {
    static const QRegularExpression real("^[+-]?(?:[0-9]+(?:\\.[0-9]*)?|\\.[0-9]+)(?:[eEdD][+-]?[0-9]+)?$");
    if (!real.match(text).hasMatch())
        return false;
    const auto value = fortranNumber(text);
    number = value.value_or(0);
    return value.has_value();
}
// The options with their display texts (label, help, defaultText, choice labels) as source texts;
// nwchemAdvancedOptions translates them.
QVector<AdvancedOption> advancedOptionSources() {
    return {
        owned(numeric("scf_thresh", "scf", QT_TR_NOOP("波動関数の収束閾値"), "thresh",
                      QT_TR_NOOP("上の「SCF収束」を上書きします。"), QT_TR_NOOP("SCF収束に従う"), 1e-12,
                      1e-2)),
        numeric("scf_tol2e", "scf", QT_TR_NOOP("積分の打切り閾値"), "tol2e",
                QT_TR_NOOP("二電子積分のスクリーニング精度を指定します。"),
                QT_TR_NOOP("NWChemがthreshから決定"), 1e-16, 1e-4),
        flag("scf_direct", "scf", QT_TR_NOOP("積分を毎回再計算"), "direct",
             QT_TR_NOOP("SCFの積分キャッシュを使用しません。MP2/CCSD自身のディスク使用は別設定です。")),
        choice("scf_solver", "scf", QT_TR_NOOP("SCF収束法"), "diis",
               QT_TR_NOOP("DIISは閉殻RHF専用です。開殻にはNWChem既定の収束法を使います。"),
               {{"diis", QT_TR_NOOP("DIIS（閉殻RHF）")}}),
        when([](const QJsonObject &a) { return a["scf_solver"] == "diis"; },
             QT_TR_NOOP("HF・MP2・CCSD（SCF収束法がDIISのとき）"),
             numeric("scf_diisbas", "scf", QT_TR_NOOP("DIIS部分空間の大きさ"), "diisbas",
                     QT_TR_NOOP("上のSCF収束法でDIISを選んだ場合のみ使用します。"), "5", 2, 50, true)),
        owned(numeric("dft_energy", "dft", QT_TR_NOOP("エネルギー収束閾値 / Hartree"), "convergence energy",
                      QT_TR_NOOP("上の「SCF収束」から決まるDFTのエネルギー収束を上書きします。"),
                      QT_TR_NOOP("SCF収束に従う"), 1e-12, 1e-2)),
        owned(numeric("dft_density", "dft", QT_TR_NOOP("密度収束閾値"), "convergence density",
                      QT_TR_NOOP("DFT密度の収束閾値を個別に指定します。"), QT_TR_NOOP("SCF収束に従う"), 1e-12,
                      1e-2)),
        owned(numeric("dft_gradient", "dft", QT_TR_NOOP("軌道勾配の収束閾値"), "convergence gradient",
                      QT_TR_NOOP("原子核の勾配ではなく、電子状態の軌道勾配です。"),
                      QT_TR_NOOP("SCF収束に従う"), 1e-12, 1e-2)),
        numeric("dft_damp", "dft", QT_TR_NOOP("密度のダンピング / %"), "convergence damp",
                QT_TR_NOOP("前反復の密度を混ぜる割合です。例: 70は前反復を70%使用します。"),
                QT_TR_NOOP("NWChem既定"), 0, 99, true),
        numeric("dft_ncydp", "dft", QT_TR_NOOP("初期ダンピングの反復数"), "convergence ncydp",
                QT_TR_NOOP("初期段階でダンピングを行う反復数を指定します。"), "2", 0, 10000, true),
        numeric("dft_lshift", "dft", QT_TR_NOOP("レベルシフト / Hartree"), "convergence lshift",
                QT_TR_NOOP("空軌道ブロックの対角成分に加えるシフトです。"), "0.5", 0, 10),
        numeric("dft_diis", "dft", QT_TR_NOOP("DIISのFock行列数"), "convergence diis",
                QT_TR_NOOP("収束加速に保持するFock行列数です。増やすとメモリ使用量が増えます。"), "10", 4, 50,
                true),
        flag("dft_direct", "dft", QT_TR_NOOP("DFT積分を毎回再計算"), "direct",
             QT_TR_NOOP("DFTの積分キャッシュを使用しません。")),
        owned(flag("dft_grid_nodisk", "dft", QT_TR_NOOP("グリッドをディスクに保存しない"), "grid nodisk",
                   QT_TR_NOOP("グリッド精度は上の「DFT積分グリッド」を使用します。"))),
        owned(numeric(
            "corr_freeze", "correlation", QT_TR_NOOP("凍結する占有軌道数"), "freeze",
            QT_TR_NOOP(
                "上の「相関計算で内殻を凍結」（freeze atomic）を上書きします。0は凍結なし。最低エネルギー側"
                "から数えます。"),
            QT_TR_NOOP("内殻凍結の設定に従う"), 0, 100000, true)),
        within(NwchemScope::Mp2, flag("mp2_tight", "correlation", QT_TR_NOOP("MP2の精度を厳密にする"),
                                      "tight", QT_TR_NOOP("MP2の積分・SCF・CPHF精度を厳密にします。"))),
        within(NwchemScope::Mp2,
               numeric("mp2_scratchdisk", "correlation", QT_TR_NOOP("MP2作業ディスク / MB・プロセス"),
                       "scratchdisk", QT_TR_NOOP("半直接MP2の積分変換用ディスク容量を制限します。"),
                       QT_TR_NOOP("NWChem既定"), 1, 1000000, true)),
        within(NwchemScope::Ccsd,
               owned(numeric("cc_thresh", "correlation", QT_TR_NOOP("CC反復の収束閾値"), "thresh",
                             QT_TR_NOOP("CCSD/CCSD(T)のエネルギーと振幅の収束を制御します。"),
                             QT_TR_NOOP("1e-7（MolForma）"), 1e-12, 1e-3))),
        within(NwchemScope::Ccsd, numeric("cc_tol2e", "correlation", QT_TR_NOOP("CC積分の打切り閾値"),
                                          "tol2e", QT_TR_NOOP("NWChemのCCSDで調整可能な積分に適用します。"),
                                          QT_TR_NOOP("NWChem既定"), 1e-16, 1e-12)),
        within(NwchemScope::Ccsd,
               numeric("cc_diisbas", "correlation", QT_TR_NOOP("CC DIIS部分空間"), "diisbas",
                       QT_TR_NOOP("大きくするとCC反復のメモリ使用量が増えます。"), "5", 2, 50, true)),
        within(NwchemScope::Ccsd,
               flag("cc_nodisk", "correlation", QT_TR_NOOP("CC積分をディスクに保存しない"), "nodisk",
                    QT_TR_NOOP("必要な積分を再計算します。SCFのdirect設定とは独立です。"))),
        numeric("driver_gmax", "driver", QT_TR_NOOP("勾配の最大成分 / Hartree・Bohr⁻¹"), "gmax",
                QT_TR_NOOP("上の「最適化収束」を個別に上書きします。"), QT_TR_NOOP("最適化収束に従う"), 1e-9,
                0.1),
        numeric("driver_grms", "driver", QT_TR_NOOP("勾配のRMS / Hartree・Bohr⁻¹"), "grms",
                QT_TR_NOOP("最適化の勾配RMSの収束条件です。"), QT_TR_NOOP("最適化収束に従う"), 1e-9, 0.1),
        numeric("driver_xmax", "driver", QT_TR_NOOP("変位の最大成分 / Bohr"), "xmax",
                QT_TR_NOOP("Cartesian変位の最大成分に対する収束条件です。"), QT_TR_NOOP("最適化収束に従う"),
                1e-9, 1),
        numeric("driver_xrms", "driver", QT_TR_NOOP("変位のRMS / Bohr"), "xrms",
                QT_TR_NOOP("Cartesian変位のRMSに対する収束条件です。"), QT_TR_NOOP("最適化収束に従う"), 1e-9,
                1),
        numeric("driver_trust", "driver", QT_TR_NOOP("最適化のステップ幅 / Bohr"), "trust",
                QT_TR_NOOP("DRIVERのtrust radius。座標の出力単位によらず原子単位です。"), "0.3", 1e-4, 2),
        numeric("driver_eprec", "driver", QT_TR_NOOP("エネルギーの計算精度 / Hartree"), "eprec",
                QT_TR_NOOP("線形探索で想定するエネルギー精度です。収束条件そのものではありません。"),
                QT_TR_NOOP("HF等: 1e-7 / DFT: 5e-6"), 1e-12, 1e-3),
        owned(flag("driver_xyz", "driver", QT_TR_NOOP("最適化の各構造をXYZに出力"), "xyz",
                   QT_TR_NOOP("「入力ファイル」の計算名をファイル名の接頭辞に使用します。"))),
        within(
            NwchemScope::UnconstrainedOptimization,
            owned(flag(
                "driver_cartesian", "driver", QT_TR_NOOP("Cartesian座標で最適化（noautoz）"), "noautoz",
                QT_TR_NOOP("固定原子・ゴーストのない最適化は、NWChemの自動内部座標（autoz）で行います。弱く結"
                           "合した錯体などで収束しにくい場合に、Cartesian座標へ切り替えます。")))),
        option("freq_temperatures", "frequency", QT_TR_NOOP("熱化学の温度 / K"), "temp",
               QT_TR_NOOP("空白区切りで1〜20個指定します。温度数は自動出力します。"), "298.15",
               AdvancedKind::Temperatures, 1, 10000),
        within(NwchemScope::NumericalHessian,
               numeric("freq_fd_delta", "frequency", QT_TR_NOOP("数値Hessianの差分幅 / Bohr"), "fd_delta",
                       QT_TR_NOOP("数値Hessianを使用する場合のみ有効です。解析Hessianでは保留します。"),
                       QT_TR_NOOP("DFT: 0.010 / その他: 0.001"), 1e-5, 0.1)),
        within(NwchemScope::AnalyticHessian,
               owned(numeric("hessian_thresh", "frequency", QT_TR_NOOP("解析Hessianの波動関数精度"),
                             "hessian thresh", QT_TR_NOOP("解析Hessianに必要なSCF/DFTの精度を指定します。"),
                             "1e-6", 1e-12, 1e-3))),
        owned(
            flag("freq_animate", "frequency", QT_TR_NOOP("振動モードのXYZを出力"), "animate",
                 QT_TR_NOOP("各振動モードのアニメーション用XYZを生成します。計算名を接頭辞に使用します。"))),
        numeric("cosmo_minbem", "cosmo", QT_TR_NOOP("空洞表面の分割レベル"), "minbem",
                QT_TR_NOOP("大きくすると表面分割が細かくなります。このUIでは0〜4を扱います。"), "2", 0, 4,
                true),
        choice("cosmo_ificos", "cosmo", QT_TR_NOOP("空洞表面の初期多面体"), "ificos",
               QT_TR_NOOP("正二十面体は正八面体より細かい表面になります。"),
               {{"0", QT_TR_NOOP("正八面体")}, {"1", QT_TR_NOOP("正二十面体")}}),
        choice("cosmo_screen", "cosmo", QT_TR_NOOP("誘電遮蔽のスケーリング"), "screen",
               QT_TR_NOOP("idealでは「周囲の環境」の比誘電率を使用しません。"),
               {{"st", "Stefanovich–Truong"},
                {"ks", "Klamt–Schüürmann"},
                {"ideal", QT_TR_NOOP("完全導体（ideal）")}}),
        numeric("cosmo_zeta", "cosmo", QT_TR_NOOP("表面電荷の幅"), "zeta",
                QT_TR_NOOP("York–Karplus COSMOのGaussian表面電荷幅を制御します。"), "0.98", 0.01, 10),
        owned(choice(
            "vectors_guess", "files", QT_TR_NOOP("初期分子軌道"), "vectors input",
            QT_TR_NOOP("相関計算では参照SCFに適用します。ファイル指定では原子順・基底との整合を実行時に確"
                       "認してくださ"
                       "い。"),
            {{"atomic", QT_TR_NOOP("原子密度の重ね合わせ")},
             {"hcore", QT_TR_NOOP("一電子Hamiltonian")},
             {"file", QT_TR_NOOP("既存movecsファイル")}})),
        when(
            [](const QJsonObject &a) { return a["vectors_guess"] == "file"; },
            QT_TR_NOOP("初期分子軌道がファイル指定のとき"),
            owned(path("vectors_input", QT_TR_NOOP("入力movecsファイル"), "vectors input",
                       QT_TR_NOOP("初期分子軌道がファイル指定のときに使用します。パスは計算実行先を基準とし、"
                                  "ここではファイルを読みません。")))),
        owned(
            path("vectors_output", QT_TR_NOOP("出力movecsファイル"), "vectors output",
                 QT_TR_NOOP("相対パスはpermanent内、./で始めるとジョブ内に保存します。既存movecsを読む場合は"
                            "入力とは別の出力先を指定してください。それ以外は空欄でNWChem既定です。"))),
        path("scratch_dir", QT_TR_NOOP("作業ファイルのディレクトリ"), "scratch_dir",
             QT_TR_NOOP("実行先に存在する、空白・:を含まないパスを指定します。MolFormaは作成しません。")),
        path("permanent_dir", QT_TR_NOOP("永続ファイルのディレクトリ"), "permanent_dir",
             QT_TR_NOOP("データベース・軌道等の保存先。空白・:は未対応です。環境変数は展開しません。")),
        flag("echo", "files", QT_TR_NOOP("入力を出力ログへ表示"), "echo",
             QT_TR_NOOP("NWChemの入力エコーを有効にします。")),
        flag("molden_output", "visualization", QT_TR_NOOP("MOLDENファイルを出力"), "property moldenfile",
             QT_TR_NOOP(
                 "計算終了後のHF/KS分子軌道を〈計算名〉.moldenへ出力します。MP2/CCSDでは参照HFの軌道です。")),
        when(
            [](const QJsonObject &a) { return a["molden_output"].toBool(); },
            QT_TR_NOOP("MOLDEN出力がオンのとき"),
            choice("molden_norm", "visualization", QT_TR_NOOP("MOLDENの基底正規化"), "molden_norm",
                   QT_TR_NOOP("NWChem規約はプリミティブの正規化因子を含みます。標準MOLDENの係数を読むソフトで"
                              "はNONEを選びます。"),
                   {{"nwchem", QT_TR_NOOP("NWChem規約")}, {"none", QT_TR_NOOP("未正規化（NONE）")}},
                   QT_TR_NOOP("NWChem規約"))),
        flag("cube_output", "visualization", QT_TR_NOOP("CUBEファイルを出力"), "dplot gaussian",
             QT_TR_NOOP(
                 "計算終了後のHF/KS電子密度または分子軌道を出力します。MP2/CCSDの相関密度は出力しません。")),
        when(cubeOutput, QT_TR_NOOP("CUBE出力がオンのとき"),
             choice("cube_type", "visualization", QT_TR_NOOP("CUBEの内容"), "spin / orbitals view",
                    QT_TR_NOOP(
                        "密度は占有数を反映し、分子軌道は符号付きの軌道関数を出力します。遷移密度と差密度も"
                        "符号付きです。励起状態の3種類にはTDDFTが必要で、励起状態の密度と差密度はTDDFTの勾配"
                        "計算（task tddft gradient）で求めます。"),
                    {{"density", QT_TR_NOOP("全電子密度（Alpha + Beta）")},
                     {"alpha_density", QT_TR_NOOP("Alpha電子密度")},
                     {"beta_density", QT_TR_NOOP("Beta電子密度")},
                     {"spin_density", QT_TR_NOOP("スピン密度（Alpha − Beta）")},
                     {"orbital", QT_TR_NOOP("分子軌道")},
                     {"transition_density", QT_TR_NOOP("遷移密度（TDDFTの励起状態）")},
                     {"excited_density", QT_TR_NOOP("励起状態の電子密度（TDDFT勾配）")},
                     {"difference_density", QT_TR_NOOP("差密度（励起状態 − 基底状態、TDDFT勾配）")}},
                    QT_TR_NOOP("全電子密度"))),
        when(cubeExcited, QT_TR_NOOP("CUBEの内容が励起状態のとき"),
             numeric(
                 "cube_root", "visualization", QT_TR_NOOP("励起状態の番号"), "root",
                 QT_TR_NOOP("TDDFTで求める励起状態の何番目か（1から、エネルギーの低い順）。一重項と三重項を"
                            "求めるときは一重項の番号です。"),
                 "1", 1, 1000, true)),
        when(cubeOrbital, QT_TR_NOOP("CUBEの内容が分子軌道のとき"),
             choice("cube_spin", "visualization", QT_TR_NOOP("分子軌道のスピン"), "spin",
                    QT_TR_NOOP("Betaの軌道関数はUHF/UKSで指定できます。制限計算ではAlphaを使ってください。"),
                    {{"alpha", "Alpha"}, {"beta", QT_TR_NOOP("Beta（非制限計算）")}}, "Alpha")),
        when(cubeOrbital, QT_TR_NOOP("CUBEの内容が分子軌道のとき"),
             choice(
                 "cube_orbital", "visualization", QT_TR_NOOP("出力する分子軌道"), "orbitals view",
                 QT_TR_NOOP("HOMO/LUMOは電子数・多重度とスピンから番号を決めます。番号指定は1から数えます。"),
                 {{"homo", "HOMO"}, {"lumo", "LUMO"}, {"index", QT_TR_NOOP("軌道番号で指定")}}, "HOMO")),
        when([](const QJsonObject &a) { return cubeOrbital(a) && a["cube_orbital"] == "index"; },
             QT_TR_NOOP("CUBEで分子軌道を番号指定するとき"),
             numeric(
                 "cube_index", "visualization", QT_TR_NOOP("分子軌道番号"), "orbitals view; 1; index",
                 QT_TR_NOOP("番号指定時に必要です。軌道の総数は実行時の基底に依存し、NWChemが確認します。"),
                 QT_TR_NOOP("番号を指定してください"), 1, 100000, true)),
        when(
            cubeOutput, QT_TR_NOOP("CUBE出力がオンのとき"),
            option("cube_filename", "visualization", QT_TR_NOOP("CUBEファイル名"), "output",
                   QT_TR_NOOP("英数字・_・-・.で指定し、拡張子は.cubeまたは.cub。ディレクトリは永続ファイルの"
                              "設定に従います。"),
                   QT_TR_NOOP("〈計算名〉_〈内容・軌道番号〉.cube"), AdvancedKind::Path)),
        when(blankAxis, QT_TR_NOOP("CUBE出力（X/Y/Zの範囲に空欄があるとき）"),
             numeric("cube_padding", "visualization", QT_TR_NOOP("入力構造からの余白 / Å"),
                     "limitxyz units angstrom",
                     QT_TR_NOOP("空欄の軸範囲は入力構造の最小・最大座標にこの余白を加えます。最適化後の範囲を"
                                "自動追跡しません。"),
                     "3", 0.1, 100)),
        when(blankAxis, QT_TR_NOOP("CUBE出力（X/Y/Zの範囲に空欄があるとき）"),
             numeric(
                 "cube_divisions", "visualization", QT_TR_NOOP("最長辺の分割数"), "limitxyz",
                 QT_TR_NOOP("格子間隔は全軸で同じで、最も長い辺をこの数で分割します（各軸の格子点数は分割数+"
                            "1）。X/Y/Zの個別指定を優先します。全体で200万格子点まで。"),
                 "40", 1, 1000, true)),
        when(cubeOutput, QT_TR_NOOP("CUBE出力がオンのとき"),
             option("cube_x", "visualization", QT_TR_NOOP("X範囲・分割数"), "limitxyz X",
                    QT_TR_NOOP("最小値 最大値 分割数を空白区切りで指定。座標はÅ。例: -3 3 40。"),
                    QT_TR_NOOP("入力構造＋余白・共通の格子間隔"), AdvancedKind::GridAxis, -100000, 100000)),
        when(cubeOutput, QT_TR_NOOP("CUBE出力がオンのとき"),
             option("cube_y", "visualization", QT_TR_NOOP("Y範囲・分割数"), "limitxyz Y",
                    QT_TR_NOOP("最小値 最大値 分割数を空白区切りで指定。座標はÅ。例: -3 3 40。"),
                    QT_TR_NOOP("入力構造＋余白・共通の格子間隔"), AdvancedKind::GridAxis, -100000, 100000)),
        when(cubeOutput, QT_TR_NOOP("CUBE出力がオンのとき"),
             option("cube_z", "visualization", QT_TR_NOOP("Z範囲・分割数"), "limitxyz Z",
                    QT_TR_NOOP("最小値 最大値 分割数を空白区切りで指定。座標はÅ。例: -3 3 40。"),
                    QT_TR_NOOP("入力構造＋余白・共通の格子間隔"), AdvancedKind::GridAxis, -100000, 100000))};
}
QVector<AdvancedOption> translatedAdvancedOptions() {
    auto options = advancedOptionSources();
    for (auto &o : options) {
        o.label = translated(o.label);
        o.help = translated(o.help);
        o.defaultText = translated(o.defaultText);
        o.scopeText = translated(o.scopeText);
        for (auto &c : o.choices)
            c.label = translated(c.label);
    }
    return options;
}
} // namespace
const QVector<AdvancedOption> &nwchemAdvancedOptions() {
    // One copy per interface language, built when first used in that language. Keys, groups and
    // keywords are identifiers and stay the same in both.
    if (english()) {
        static const auto options = translatedAdvancedOptions();
        return options;
    }
    static const auto options = translatedAdvancedOptions();
    return options;
}
QVector<NwchemChoice> nwchemAdvancedGroups() {
    return {
        {"scf", tr("HF / 参照SCF")},         {"dft", "DFT"},
        {"correlation", "MP2 / CCSD"},       {"driver", tr("DRIVER 最適化")},
        {"frequency", tr("振動数・熱化学")}, {"cosmo", "COSMO"},
        {"files", tr("軌道・ファイル")},     {"visualization", tr("可視化ファイル出力（CUBE / MOLDEN）")}};
}
QJsonObject nwchemAdvanced(const Document &d) {
    return nwchemConfig(d).advanced.rawOverrides;
}
bool nwchemAdvancedApplies(const AdvancedOption &o, const Document &d) {
    const auto &cfg = nwchemConfig(d);
    return nwchemScopeApplies(o.scope, cfg, &d) && (!o.condition || o.condition(cfg.advanced.rawOverrides));
}
QString nwchemAdvancedScope(const AdvancedOption &o) {
    return o.scopeText.isEmpty() ? nwchemScopeText(o.scope) : o.scopeText;
}
QString nwchemAdvancedDefault(const AdvancedOption &o, const Document &d) {
    const auto &cfg = nwchemConfig(d);
    const auto &s = cfg.raw;
    const auto label = [](const QString &key, const QString &value) {
        for (const auto &c : nwchemChoices(key))
            if (c.value == value)
                return c.label;
        return value;
    };
    if (QStringList{"scf_thresh", "dft_energy", "dft_density", "dft_gradient"}.contains(o.key)) {
        const auto threshold = nwchemScfThreshold(s);
        return tr("%1（SCF収束: %2）")
            .arg(threshold.isEmpty() ? tr("NWChem既定") : threshold,
                 label("scf_convergence", cfg.scfConvergence));
    }
    if (o.key == "corr_freeze")
        return cfg.freezeCore ? tr("atomic（内殻凍結）") : tr("0（凍結なし）");
    // NWChem's DRIVER criteria for the keyword MolForma writes (default, tight, loose).
    static const QHash<QString, std::array<const char *, 4>> criteria{
        {"default", {"0.00045", "0.0003", "0.0018", "0.0012"}},
        {"tight", {"0.000015", "0.00001", "0.00006", "0.00004"}},
        {"loose", {"0.0045", "0.003", "0.018", "0.012"}}};
    static const QStringList driver{"driver_gmax", "driver_grms", "driver_xmax", "driver_xrms"};
    if (const int index = driver.indexOf(o.key); index >= 0) {
        const auto &convergence = cfg.optConvergence;
        if (criteria.contains(convergence))
            return tr("%1（最適化収束: %2）")
                .arg(QString(criteria[convergence][index]), label("opt_convergence", convergence));
    }
    const bool dft = cfg.calculation().dft();
    if (o.key == "driver_eprec")
        return dft ? tr("5e-6（DFT）") : "1e-7";
    if (o.key == "freq_fd_delta")
        return dft ? tr("0.010（DFT）") : "0.001";
    // A bare number is NWChem's own default; the output options' numbers are MolForma's.
    bool number = false;
    o.defaultText.toDouble(&number);
    return number && o.group != "visualization" ? tr("%1（NWChem既定）").arg(o.defaultText) : o.defaultText;
}
QString nwchemAdvancedBlock(const AdvancedOption &o, const Document &d) {
    const auto calculation = nwchemConfig(d).calculation();
    if (o.key.startsWith("vectors_"))
        return calculation.dft() ? "dft" : "scf";
    if (o.key == "driver_cartesian")
        return "geometry";
    if (o.key == "hessian_thresh")
        return "hessian";
    if (o.group == "files")
        return o.keyword;
    if (o.group == "correlation")
        return calculation.method == NwchemMethod::Mp2 ? "mp2" : "ccsd";
    if (o.group == "frequency")
        return "freq";
    if (o.group == "visualization")
        return o.key.startsWith("molden_") ? "property" : "dplot";
    return o.group;
}
QString nwchemAdvancedError(const AdvancedOption &o, const QJsonValue &v) {
    if (v.isUndefined())
        return {};
    if (o.kind == AdvancedKind::Real || o.kind == AdvancedKind::Integer) {
        double n = v.toDouble();
        if (!v.isDouble() || !std::isfinite(n) || n < o.minimum || n > o.maximum ||
            (o.kind == AdvancedKind::Integer && std::floor(n) != n))
            return (o.kind == AdvancedKind::Integer ? tr("%1〜%2の整数を指定してください。")
                                                    : tr("%1〜%2の数値を指定してください。"))
                .arg(number(o.minimum), number(o.maximum));
    } else if (o.kind == AdvancedKind::Flag) {
        if (!v.isBool())
            return tr("真偽値を指定してください。");
    } else if (o.kind == AdvancedKind::Choice) {
        if (!v.isString() || std::none_of(o.choices.begin(), o.choices.end(),
                                          [&](const auto &c) { return c.value == v.toString(); }))
            return tr("対応していない選択値です。");
    } else if (o.kind == AdvancedKind::Path) {
        const auto text = v.toString();
        if (!v.isString() || text.trimmed().isEmpty() || text.size() > 240 ||
            text.contains(QRegularExpression("[\\x00-\\x1f\\x7f\"\\\\;#]")))
            return tr("パスは240文字以内で、改行・引用符・\\・;・#を含めず指定してください。");
        // Startup directory directives use a different parser from VECTORS:
        // quotes are literal, whitespace separates paths and ':' introduces a host/process selector.
        if (o.key.endsWith("_dir") && text.contains(QRegularExpression("[\\s:']")))
            return tr("ディレクトリには空白・:・引用符を含まない単一のパスを指定してください。");
        if (o.key == "vectors_input" &&
            QStringList{"atomic", "hcore", "project", "fragment"}.contains(text.toLower()))
            return tr("予約語と同じファイル名には ./ を付けてください。");
        if (o.key == "cube_filename" && !QRegularExpression("^[A-Za-z0-9][A-Za-z0-9_.-]{0,114}\\.(cube|cub)$",
                                                            QRegularExpression::CaseInsensitiveOption)
                                             .match(text)
                                             .hasMatch())
            return tr("パスを含めず、英数字で始まる120文字以内の.cube / .cubファイル名を指定してください。");
    } else if (o.kind == AdvancedKind::GridAxis) {
        const auto values = v.toArray();
        if (!v.isArray() || values.size() != 3)
            return tr("最小値 最大値 分割数の3個を指定してください。");
        for (const auto &value : values)
            if (!value.isDouble() || !std::isfinite(value.toDouble()))
                return tr("有限の数値を指定してください。");
        if (values[0].toDouble() < o.minimum || values[1].toDouble() > o.maximum ||
            values[0].toDouble() >= values[1].toDouble())
            return tr("範囲は−100000〜100000 Åで、最小値 < 最大値にしてください。");
        const auto n = values[2].toDouble();
        if (n < 1 || n > 1000 || n != std::floor(n))
            return tr("分割数は1〜1000の整数にしてください。");
    } else if (o.kind == AdvancedKind::Temperatures) {
        if (!v.isArray() || v.toArray().isEmpty() || v.toArray().size() > 20)
            return tr("温度を空白区切りで1〜20個指定してください。");
        for (const auto &item : v.toArray())
            if (!item.isDouble() || !std::isfinite(item.toDouble()) || item.toDouble() < o.minimum ||
                item.toDouble() > o.maximum)
                return tr("温度は1〜10000 Kで指定してください。");
    }
    return {};
}
QJsonValue parseNwchemAdvanced(const AdvancedOption &o, const QString &text) {
    const auto trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return QJsonValue::Undefined;
    if (o.kind == AdvancedKind::Real || o.kind == AdvancedKind::Integer) {
        double n;
        return realNumber(trimmed, n) ? QJsonValue(n) : QJsonValue(trimmed);
    }
    if (o.kind == AdvancedKind::Temperatures || o.kind == AdvancedKind::GridAxis) {
        QJsonArray values;
        for (const auto &part : trimmed.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts)) {
            double n;
            if (!realNumber(part, n))
                return trimmed;
            values.append(n);
        }
        return values;
    }
    return trimmed;
}
QString nwchemAdvancedText(const QJsonValue &v) {
    if (v.isDouble())
        return number(v.toDouble());
    if (v.isArray()) {
        QStringList parts;
        for (const auto &n : v.toArray())
            parts << nwchemAdvancedText(n);
        return parts.join(' ');
    }
    if (v.isObject())
        return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    if (v.isNull())
        return "null";
    return v.toVariant().toString();
}
void setNwchemAdvanced(Document &d, const QString &key, const QJsonValue &value) {
    auto s = d.data().value("nwchem").toObject(), a = s.value("advanced").toObject();
    if (value.isUndefined())
        a.remove(key);
    else
        a[key] = value;
    if (a.isEmpty())
        s.remove("advanced");
    else
        s["advanced"] = a;
    if (!s.isEmpty() || d.data().contains("nwchem"))
        d.setDataEntry("nwchem", s);
}
void resetNwchemAdvanced(Document &d, const QString &group) {
    for (const auto &o : nwchemAdvancedOptions())
        if (group.isEmpty() || o.group == group)
            setNwchemAdvanced(d, o.key, QJsonValue::Undefined);
}
void validateNwchemAdvanced(const Document &d, NwchemValidation &r) {
    const auto s = nwchemSettings(d), a = nwchemAdvanced(d);
    if (s.contains("advanced") && !s["advanced"].isObject())
        r.error("advanced.object", "advanced", tr("NWChem詳細設定はオブジェクトである必要があります。"));
    QStringList pending, pendingKeys;
    QSet<QString> known;
    for (const auto &o : nwchemAdvancedOptions()) {
        known.insert(o.key);
        if (!a.contains(o.key))
            continue;
        if (!nwchemAdvancedApplies(o, d)) {
            pending << o.label;
            pendingKeys << o.key;
            continue;
        }
        const auto error = nwchemAdvancedError(o, a[o.key]);
        if (!error.isEmpty())
            r.error("advanced.value", "advanced:" + o.key, tr("詳細設定「%1」: %2").arg(o.label, error));
    }
    for (auto it = a.begin(); it != a.end(); ++it)
        if (!known.contains(it.key()))
            r.warning("advanced.unknown", "advanced:" + it.key(),
                      tr("未対応の詳細設定を保持していますが出力しません: %1").arg(it.key()));
    if (!pending.isEmpty())
        r.warning("advanced.pending", "advanced:" + pendingKeys.first(),
                  tr("現在の計算では保留（入力に出力しません）: %1").arg(pending.join(tr("、"))));
    if (!NwchemCalculation(s).dft() && a["scf_solver"] == "diis" && r.reference != "rhf")
        r.error("advanced.diis", "advanced:scf_solver",
                tr("NWChemのSCF DIISは閉殻RHFでのみ使用できます。SCF収束法を既定へ戻してください。"));
    if (a["vectors_guess"] == "file") {
        if (!a.contains("vectors_input"))
            r.error("vectors.missing", "advanced:vectors_input",
                    tr("初期分子軌道のmovecsファイルを指定してください。"));
        else
            r.warning("vectors.notice", "advanced:vectors_input",
                      tr("初期軌道ファイルは計算実行先に必要です。原子順・基底との整合を確認してください。"));
        if (!a.contains("vectors_output"))
            r.error("vectors.output_missing", "advanced:vectors_output",
                    tr("初期軌道を上書きしないよう、別の出力movecsファイルを指定してください。"));
    }
    if (a.contains("vectors_input") && a["vectors_guess"] == "file" &&
        a["vectors_input"] == a["vectors_output"])
        r.error("vectors.same_path", "advanced:vectors_output",
                tr("入力・出力movecsには別のファイル名を指定してください。"));
    if (s["solvent"] != "none" && a["cosmo_screen"] == "ideal")
        r.warning("cosmo.ideal", "advanced:cosmo_screen",
                  tr("COSMOのideal指定により、比誘電率の設定は使用しません。"));
    validateNwchemOutput(d, r);
}
QString nwchemAdvancedNumber(const Document &d, const QString &key, const QString &fallback) {
    const auto a = nwchemAdvanced(d);
    return a.contains(key) ? number(a[key].toDouble()) : fallback;
}
QVector<DeckLine> nwchemAdvancedDeckLines(const Document &d, const QString &group) {
    const auto &cfg = nwchemConfig(d);
    const auto &a = cfg.advanced.rawOverrides;
    QVector<DeckLine> lines;
    for (const auto &o : nwchemAdvancedOptions()) {
        if (o.group == "visualization" || o.group == "files" || o.group != group || !a.contains(o.key) ||
            !nwchemAdvancedApplies(o, d))
            continue;
        if (!nwchemAdvancedError(o, a[o.key]).isEmpty())
            fail(tr("不正なNWChem詳細設定: %1").arg(o.key));
        if (!o.written) // Replaces an existing directive, or needs the structured output below.
            continue;
        QString text;
        if (o.kind == AdvancedKind::Flag) {
            if (a[o.key].toBool())
                text = "  " + o.keyword;
        } else if (o.kind == AdvancedKind::Temperatures)
            text =
                "  temp " + QString::number(a[o.key].toArray().size()) + ' ' + nwchemAdvancedText(a[o.key]);
        else if (o.key == "scf_solver")
            text = "  diis";
        else
            text = "  " + o.keyword + ' ' + nwchemAdvancedText(a[o.key]);
        if (!text.isEmpty())
            lines << DeckLine{text, true, false, {o.key}};
    }
    if (group == "vectors") {
        const auto guess = a["vectors_guess"].toString();
        QString line;
        if (!guess.isEmpty())
            line += " input " + (guess == "file" ? "\"" + a["vectors_input"].toString() + "\"" : guess);
        if (a.contains("vectors_output"))
            line += " output \"" + a["vectors_output"].toString() + "\"";
        if (!line.isEmpty())
            lines << DeckLine{
                "  vectors" + line, true, false, {"vectors_guess", "vectors_input", "vectors_output"}};
    }
    if (group == "frequency" && cfg.advanced.frequency.animate) {
        lines << DeckLine{"  animate", true, false, {"freq_animate"}}
              << DeckLine{"  filename " + cfg.start + "_vib", true, false, {"freq_animate"}};
    }
    if (group == "driver" && cfg.advanced.driver.xyz)
        lines << DeckLine{"  xyz " + cfg.start + "_opt", true, false, {"driver_xyz"}};
    return lines;
}
QVector<DeckBlock> nwchemAdvancedFileBlocks(const Document &d) {
    const auto &a = nwchemConfig(d).advanced.rawOverrides;
    QVector<DeckBlock> blocks;
    for (const auto &o : nwchemAdvancedOptions()) {
        if (o.group != "files" || !a.contains(o.key) || !nwchemAdvancedApplies(o, d))
            continue;
        if (!nwchemAdvancedError(o, a[o.key]).isEmpty())
            fail(tr("不正なNWChem詳細設定: %1").arg(o.key));
        if (!o.written)
            continue;
        QString text;
        if (o.kind == AdvancedKind::Flag) {
            if (a[o.key].toBool())
                text = "  " + o.keyword;
        } else if (o.kind == AdvancedKind::Path)
            text = "  " + o.keyword + ' ' + a[o.key].toString();
        else
            text = "  " + o.keyword + ' ' + nwchemAdvancedText(a[o.key]);
        if (!text.isEmpty())
            blocks << DeckBlock{
                .keyword = o.keyword, .group = "files", .lines = {DeckLine{text, true, false, {o.key}}}};
    }
    return blocks;
}
QJsonObject nwchemAdvancedPreset(const QJsonObject &settings) {
    QJsonObject result;
    for (const auto &o : nwchemAdvancedOptions())
        if (o.group != "files" && o.group != "visualization" && settings.contains(o.key))
            result[o.key] = settings[o.key];
    return result;
}
void applyNwchemAdvancedPreset(Document &d, const QJsonObject &settings) {
    for (const auto &o : nwchemAdvancedOptions())
        if (o.group != "files" && o.group != "visualization")
            setNwchemAdvanced(d, o.key, settings.value(o.key));
}
} // namespace mf
