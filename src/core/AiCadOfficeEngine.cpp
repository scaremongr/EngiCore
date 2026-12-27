#include "AiCadOfficeEngine.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiPdfVectorExtractor.h"
#include "documents/AiRasterToCadVectorizer.h"
#include "AiAgentService.h"
#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "documents/AiExcelCellText.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiOoxmlArchive.h"
#include "AiPrivacyShield.h"
#include "AiToolCancellation.h"
#include "AiWindowsOcr.h"
#include "AiWordProEngine.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiExcelWorkbookModel.h"
#include "documents/AiPdfPreflight.h"
#include "documents/AiOoxmlPackage.h"
#include "documents/AiWordDocumentModel.h"
#include "documents/AiWordReviewEngine.h"
#include "documents/AiWordSchemaAndIds.h"
#include "documents/AiWordTextOps.h"
#include "engineering/AiIfc2dSlicer.h"
#include "engineering/AiIfc3dSceneRenderer.h"
#include "engineering/AiParametric3dEngine.h"
#include "intl/AiDrawingProfile.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLibrary>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSet>
#include <QSharedPointer>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <QStringDecoder>
#include <QtEndian>
#include <QXmlStreamReader>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#endif
#include <ole2.h>
#include <oleauto.h>
#endif

namespace {

quint32 crc32Of(const QByteArray &data)
{
    static quint32 table[256];
    static bool inited = false;
    if (!inited) {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        inited = true;
    }
    quint32 crc = 0xFFFFFFFFu;
    for (unsigned char b : data) {
        crc = table[(crc ^ b) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

void appendLe16(QByteArray &out, quint16 v)
{
    out.append(static_cast<char>(v & 0xFF));
    out.append(static_cast<char>((v >> 8) & 0xFF));
}

void appendLe32(QByteArray &out, quint32 v)
{
    out.append(static_cast<char>(v & 0xFF));
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>((v >> 16) & 0xFF));
    out.append(static_cast<char>((v >> 24) & 0xFF));
}

// Built-in AutoLISP script that dumps layers, INSERT blocks with all ATTRIBs, and TEXT/MTEXT
// into a tab-separated UTF-8 file so AiCadOfficeEngine can build exact GOST specifications.
const char *kSpecExtractorLisp = R"LISP(
(defun vp_clean (s / r)
  (if (null s) ""
    (progn
      (setq r (vl-string-translate "\t\r\n" "   " (vl-princ-to-string s)))
      r
    )
  )
)

(defun vp_extract_spec (outpath / fh lyr ss i ent ed bname blayer attrs aent aed tag val txt)
  (vl-load-com)
  (setq fh (open outpath "w"))
  (if fh
    (progn
      ;; 1. Layers
      (setq lyr (tblnext "LAYER" T))
      (while lyr
        (write-line (strcat "LAYER\t" (vp_clean (cdr (assoc 2 lyr)))) fh)
        (setq lyr (tblnext "LAYER"))
      )
      ;; 2. Block references (INSERT) + attributes
      (setq ss (ssget "X" '((0 . "INSERT"))))
      (if ss
        (progn
          (setq i 0)
          (while (< i (sslength ss))
            (setq ent (ssname ss i)
                  ed (entget ent)
                  bname (vp_clean (cdr (assoc 2 ed)))
                  blayer (vp_clean (cdr (assoc 8 ed)))
                  attrs "")
            (if (= 1 (cdr (assoc 66 ed)))
              (progn
                (setq aent (entnext ent))
                (while (and aent (/= "SEQEND" (cdr (assoc 0 (setq aed (entget aent))))))
                  (if (= "ATTRIB" (cdr (assoc 0 aed)))
                    (progn
                      (setq tag (vp_clean (cdr (assoc 2 aed)))
                            val (vp_clean (cdr (assoc 1 aed))))
                      (setq attrs (strcat attrs (if (= attrs "") "" "; ") tag "=" val))
                    )
                  )
                  (setq aent (entnext aent))
                )
              )
            )
            (write-line (strcat "BLOCK\t" bname "\t" blayer "\t" attrs) fh)
            (setq i (1+ i))
          )
        )
      )
      ;; 3. TEXT and MTEXT
      (setq ss (ssget "X" '((0 . "TEXT,MTEXT"))))
      (if ss
        (progn
          (setq i 0)
          (while (< i (sslength ss))
            (setq ent (ssname ss i)
                  ed (entget ent)
                  blayer (vp_clean (cdr (assoc 8 ed)))
                  txt (vp_clean (cdr (assoc 1 ed))))
            (if (/= txt "")
              (write-line (strcat "TEXT\t" blayer "\t" txt) fh)
            )
            (setq i (1+ i))
          )
        )
      )
      (close fh)
    )
  )
  (princ)
)
)LISP";

QString colIndexToLetters(int colIdx)
{
    QString s;
    int n = colIdx + 1;
    while (n > 0) {
        int rem = (n - 1) % 26;
        s.prepend(QChar('A' + rem));
        n = (n - 1) / 26;
    }
    return s;
}

QChar cp1251ByteToUnicode(unsigned char b)
{
    if (b < 0x80) return QChar(b);
    if (b >= 0xC0) return QChar(static_cast<ushort>(0x0410 + (b - 0xC0)));
    static const ushort kTable[64] = {
        0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021,
        0x20AC, 0x2030, 0x0409, 0x2039, 0x040A, 0x040C, 0x040B, 0x040F,
        0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x0020, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F,
        0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6, 0x00A7,
        0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407,
        0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7,
        0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457
    };
    return QChar(kTable[b - 0x80]);
}

QString decodeCp1251(const char *data, int len)
{
    QString out;
    out.reserve(len);
    for (int i = 0; i < len; ++i) {
        out.append(cp1251ByteToUnicode(static_cast<unsigned char>(data[i])));
    }
    return out;
}

bool looksLikeBinaryData(const QByteArray &data)
{
    const int n = qMin<int>(data.size(), 4096);
    if (n == 0) return false;
    int badCtrl = 0;
    for (int i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c == 0) return true;
        if (c < 0x09 || (c > 0x0D && c < 0x20 && c != 0x1B)) {
            badCtrl++;
        }
    }
    return badCtrl * 100 > n * 12;
}

QString extractRtfText(const QByteArray &raw, bool *cutOff = nullptr)
{
    static const QSet<QByteArray> kSkipDests{
        "fonttbl", "colortbl", "stylesheet", "info", "pict", "object", "datafield",
        "fldinst", "themedata", "colorschememapping", "datastore", "latentstyles",
        "listtable", "listoverridetable", "rsidtbl", "mmathPr", "xmlnstbl", "pgdsctbl",
        "revtbl", "generator", "blipuid", "panose"
    };

    struct GroupState {
        int uc = 1;
        bool skip = false;
    };
    QList<GroupState> stack;
    stack.append(GroupState{1, false});

    QString out;
    out.reserve(raw.size() / 2);
    const int len = raw.size();
    int i = 0;
    int skipChars = 0;

    while (i < len) {
        const char ch = raw[i];
        if (ch == '{') {
            stack.append(stack.last());
            ++i;
            continue;
        }
        if (ch == '}') {
            if (stack.size() > 1) stack.removeLast();
            skipChars = 0;
            ++i;
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            ++i;
            continue;
        }
        if (ch == '\\') {
            ++i;
            if (i >= len) break;
            const char next = raw[i];
            if (next == '\\' || next == '{' || next == '}') {
                if (!stack.last().skip && skipChars == 0) out.append(QChar(next));
                else if (skipChars > 0) --skipChars;
                ++i;
                continue;
            }
            if (next == '~') {
                if (!stack.last().skip) out.append(QChar(' '));
                ++i;
                continue;
            }
            if (next == '_' || next == '-') {
                if (!stack.last().skip) out.append(QChar('-'));
                ++i;
                continue;
            }
            if (next == '*') {
                stack.last().skip = true;
                ++i;
                continue;
            }
            if (next == '\'' && i + 2 < len) {
                bool ok = false;
                const int val = QByteArray(raw.constData() + i + 1, 2).toInt(&ok, 16);
                i += 3;
                if (ok) {
                    if (skipChars > 0) {
                        --skipChars;
                    } else if (!stack.last().skip) {
                        out.append(cp1251ByteToUnicode(static_cast<unsigned char>(val)));
                    }
                }
                continue;
            }
            if (next == '\r' || next == '\n') {
                if (!stack.last().skip) out.append('\n');
                ++i;
                continue;
            }

            // Control word
            const int wordStart = i;
            while (i < len && ((raw[i] >= 'a' && raw[i] <= 'z') || (raw[i] >= 'A' && raw[i] <= 'Z'))) {
                ++i;
            }
            const QByteArray word = raw.mid(wordStart, i - wordStart);

            bool hasNum = false;
            int sign = 1;
            int num = 0;
            if (i < len && raw[i] == '-') {
                sign = -1;
                ++i;
            }
            const int numStart = i;
            while (i < len && raw[i] >= '0' && raw[i] <= '9') {
                num = qMin(100000000, num) * 10 + (raw[i] - '0');
                ++i;
                hasNum = true;
            }
            if (hasNum) num *= sign;
            else if (sign == -1) i = numStart - 1;

            if (i < len && raw[i] == ' ') ++i;

            if (word == "bin" && num > 0) {
                i += qMin(num, len - i);
                continue;
            }
            if (kSkipDests.contains(word)) {
                stack.last().skip = true;
                continue;
            }
            if (word == "uc" && hasNum) {
                stack.last().uc = qMax(0, num);
                continue;
            }
            if (word == "u" && hasNum) {
                if (!stack.last().skip) {
                    const int cp = num < 0 ? (num + 65536) : num;
                    if (cp >= 0 && cp <= 0xFFFF) out.append(QChar(static_cast<ushort>(cp)));
                }
                skipChars = stack.last().uc;
                continue;
            }
            if (!stack.last().skip) {
                if (word == "par" || word == "line" || word == "row") out.append('\n');
                else if (word == "tab") out.append('\t');
                else if (word == "cell") out.append(QStringLiteral(" | "));
                else if (word == "emdash") out.append(QChar(0x2014));
                else if (word == "endash") out.append(QChar(0x2013));
                else if (word == "lquote") out.append(QChar(0x2018));
                else if (word == "rquote") out.append(QChar(0x2019));
                else if (word == "ldblquote") out.append(QChar(0x201C));
                else if (word == "rdblquote") out.append(QChar(0x201D));
                else if (word == "bullet") out.append(QChar(0x2022));
            }
            continue;
        }

        if (skipChars > 0) {
            --skipChars;
        } else if (!stack.last().skip) {
            out.append(cp1251ByteToUnicode(static_cast<unsigned char>(ch)));
        }
        ++i;
    }

    // A whole document closes every group it opened.
    if (cutOff) *cutOff = stack.size() > 1;
    static const QRegularExpression multiNl(R"(\n{3,})");
    out.replace(multiNl, "\n\n");
    return out.trimmed();
}

/// What is missing at the end of a picture that Qt shows anyway; empty when it is whole.
QString pictureCutOffWarning(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > 512LL * 1024 * 1024) return QString();
    const QByteArray head = f.read(54);
    bool cut = false;
    if (head.startsWith("\xFF\xD8")) {
        f.seek(0);
        cut = f.readAll().lastIndexOf("\xFF\xD9") < 0;
    } else if (head.startsWith("BM") && head.size() == 54) {
        auto le32 = [&head](int at) { return qint32(qFromLittleEndian<quint32>(head.constData() + at)); };
        const qint64 bits = qFromLittleEndian<quint16>(head.constData() + 28);
        const qint64 row = (qint64(le32(18)) * bits + 31) / 32 * 4;
        if (le32(30) == 0 && le32(14) >= 40) cut = qint64(quint32(le32(10))) + row * qAbs(qint64(le32(22))) > f.size();
    }
    return cut ? QStringLiteral("Файл изображения обрывается: часть картинки (обычно нижняя) не прочитана и показана пустой.") : QString();
}

// Pure C++ OLE2 / CFBF (MS-DOC 97-2003) text extractor via FIB + Piece Table (PlcPcd).
// Zero external dependencies; never outputs raw binary garbage.
bool extractLegacyDocTextOle2(const QByteArray &raw, QString &outText, QString &errOut)
{
    auto u16 = [](const QByteArray &b, int off) -> quint16 {
        if (off < 0 || off + 2 > b.size()) return 0;
        const auto *p = reinterpret_cast<const unsigned char *>(b.constData() + off);
        return static_cast<quint16>(p[0] | (p[1] << 8));
    };
    auto u32 = [](const QByteArray &b, int off) -> quint32 {
        if (off < 0 || off + 4 > b.size()) return 0;
        const auto *p = reinterpret_cast<const unsigned char *>(b.constData() + off);
        return static_cast<quint32>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
    };

    static const unsigned char kOleMagic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    if (raw.size() < 512 || memcmp(raw.constData(), kOleMagic, 8) != 0) {
        errOut = QStringLiteral("Файл не является корректным OLE2-документом Word (.doc).");
        return false;
    }

    const quint16 sectorShift = u16(raw, 0x1E);
    const quint16 miniShift = u16(raw, 0x20);
    if (sectorShift < 9 || sectorShift > 12 || miniShift < 4 || miniShift > 9) {
        errOut = QStringLiteral("Некорректный заголовок OLE2-контейнера.");
        return false;
    }
    const quint32 sectorSize = 1u << sectorShift;
    const quint32 miniSectorSize = 1u << miniShift;
    const quint32 firstDirSector = u32(raw, 0x30);
    const quint32 miniCutoff = u32(raw, 0x38);
    const quint32 firstMiniFatSector = u32(raw, 0x3C);
    const quint32 firstDifatSector = u32(raw, 0x44);
    const quint32 numDifatSectors = u32(raw, 0x48);

    constexpr quint32 kEndOfChain = 0xFFFFFFFEu;
    constexpr quint32 kMaxRegSect = 0xFFFFFFFAu;

    auto sectorOffset = [sectorSize](quint32 sec) -> qint64 {
        return static_cast<qint64>(sec + 1) * static_cast<qint64>(sectorSize);
    };

    // 1. Collect FAT sector indices from DIFAT
    QVector<quint32> fatSectors;
    for (int i = 0; i < 109; ++i) {
        const quint32 s = u32(raw, 0x4C + i * 4);
        if (s <= kMaxRegSect) fatSectors.append(s);
    }
    quint32 curDifat = firstDifatSector;
    for (quint32 d = 0; d < numDifatSectors && curDifat <= kMaxRegSect; ++d) {
        const qint64 off = sectorOffset(curDifat);
        if (off < 0 || off + sectorSize > raw.size()) break;
        const int entries = static_cast<int>(sectorSize / 4) - 1;
        for (int i = 0; i < entries; ++i) {
            const quint32 s = u32(raw, static_cast<int>(off) + i * 4);
            if (s <= kMaxRegSect) fatSectors.append(s);
        }
        curDifat = u32(raw, static_cast<int>(off) + entries * 4);
    }

    // 2. Build FAT table
    QVector<quint32> fat;
    fat.reserve(fatSectors.size() * static_cast<int>(sectorSize / 4));
    for (quint32 fs : fatSectors) {
        const qint64 off = sectorOffset(fs);
        if (off < 0 || off + sectorSize > raw.size()) continue;
        const int entries = static_cast<int>(sectorSize / 4);
        for (int i = 0; i < entries; ++i) {
            fat.append(u32(raw, static_cast<int>(off) + i * 4));
        }
    }

    auto readFatStream = [&](quint32 startSec, quint32 maxSize) -> QByteArray {
        QByteArray out;
        quint32 sec = startSec;
        QSet<quint32> visited;
        while (sec <= kMaxRegSect && sec < static_cast<quint32>(fat.size()) && !visited.contains(sec)) {
            visited.insert(sec);
            const qint64 off = sectorOffset(sec);
            if (off < 0 || off + sectorSize > raw.size()) break;
            out.append(raw.constData() + off, static_cast<int>(sectorSize));
            if (maxSize > 0 && static_cast<quint32>(out.size()) >= maxSize) break;
            sec = fat[static_cast<int>(sec)];
        }
        if (maxSize > 0 && static_cast<quint32>(out.size()) > maxSize) {
            out.truncate(static_cast<int>(maxSize));
        }
        return out;
    };

    // 3. Build MiniFAT table
    QVector<quint32> miniFat;
    if (firstMiniFatSector <= kMaxRegSect) {
        const QByteArray mfBytes = readFatStream(firstMiniFatSector, 0);
        const int entries = mfBytes.size() / 4;
        miniFat.reserve(entries);
        for (int i = 0; i < entries; ++i) {
            miniFat.append(u32(mfBytes, i * 4));
        }
    }

    // 4. Parse Directory entries
    const QByteArray dirBytes = readFatStream(firstDirSector, 0);
    struct DirEntry {
        QString name;
        quint8 type = 0;
        quint32 startSec = kEndOfChain;
        quint32 size = 0;
    };
    QVector<DirEntry> dirs;
    for (int off = 0; off + 128 <= dirBytes.size(); off += 128) {
        const quint16 nameLen = u16(dirBytes, off + 64);
        const quint8 objType = static_cast<quint8>(dirBytes[off + 66]);
        if (objType == 0 || nameLen < 2 || nameLen > 64) continue;
        QString name;
        for (int k = 0; k + 2 < nameLen; k += 2) {
            name.append(QChar(u16(dirBytes, off + k)));
        }
        DirEntry e;
        e.name = name;
        e.type = objType;
        e.startSec = u32(dirBytes, off + 116);
        e.size = u32(dirBytes, off + 120);
        dirs.append(e);
    }

    QByteArray miniStream;
    for (const auto &d : dirs) {
        if (d.type == 5) { // Root Storage
            miniStream = readFatStream(d.startSec, d.size);
            break;
        }
    }

    auto readStreamByName = [&](const QString &targetName) -> QByteArray {
        for (const auto &d : dirs) {
            if (d.type == 2 && d.name.compare(targetName, Qt::CaseInsensitive) == 0) {
                if (d.size == 0) return {};
                if (d.size < miniCutoff && !miniStream.isEmpty() && !miniFat.isEmpty()) {
                    QByteArray out;
                    quint32 sec = d.startSec;
                    QSet<quint32> visited;
                    while (sec <= kMaxRegSect && sec < static_cast<quint32>(miniFat.size()) && !visited.contains(sec)) {
                        visited.insert(sec);
                        const qint64 off = static_cast<qint64>(sec) * static_cast<qint64>(miniSectorSize);
                        if (off < 0 || off + miniSectorSize > miniStream.size()) break;
                        out.append(miniStream.constData() + off, static_cast<int>(miniSectorSize));
                        if (static_cast<quint32>(out.size()) >= d.size) break;
                        sec = miniFat[static_cast<int>(sec)];
                    }
                    out.truncate(static_cast<int>(d.size));
                    return out;
                }
                return readFatStream(d.startSec, d.size);
            }
        }
        return {};
    };

    const QByteArray wd = readStreamByName(QStringLiteral("WordDocument"));
    if (wd.size() < 0x01AA) {
        errOut = QStringLiteral("Поток WordDocument не найден или повреждён.");
        return false;
    }

    const quint16 fibFlags = u16(wd, 0x000A);
    if ((fibFlags & 0x0100u) != 0) {
        errOut = QStringLiteral("Документ Word (.doc) защищён паролем / зашифрован.");
        return false;
    }

    const QString tableName = (fibFlags & 0x0200u) ? QStringLiteral("1Table") : QStringLiteral("0Table");
    const QByteArray tbl = readStreamByName(tableName);
    const quint32 fcClx = u32(wd, 0x01A2);
    const quint32 lcbClx = u32(wd, 0x01A6);
    if (tbl.isEmpty() || lcbClx == 0 || fcClx + lcbClx > static_cast<quint32>(tbl.size())) {
        errOut = QStringLiteral("Таблица фрагментов текста (Clx) не найдена в .doc.");
        return false;
    }

    // Locate Pcdt (0x02) inside Clx
    quint32 pos = fcClx;
    const quint32 endClx = fcClx + lcbClx;
    while (pos < endClx && static_cast<unsigned char>(tbl[static_cast<int>(pos)]) == 0x01) {
        if (pos + 3 > endClx) break;
        const quint16 cbGrpprl = u16(tbl, static_cast<int>(pos + 1));
        pos += 3 + cbGrpprl;
    }
    if (pos + 5 > endClx || static_cast<unsigned char>(tbl[static_cast<int>(pos)]) != 0x02) {
        errOut = QStringLiteral("Не найден блок PlcPcd в .doc.");
        return false;
    }

    const quint32 lcbPcd = u32(tbl, static_cast<int>(pos + 1));
    const quint32 plcStart = pos + 5;
    if (lcbPcd < 16 || plcStart + lcbPcd > static_cast<quint32>(tbl.size())) {
        errOut = QStringLiteral("Повреждена таблица PlcPcd в .doc.");
        return false;
    }

    const quint32 pieceCount = (lcbPcd - 4) / 12;
    const quint32 pcdBase = plcStart + (pieceCount + 1) * 4;

    QString rawText;
    rawText.reserve(qMin<int>(wd.size(), 512 * 1024));

    for (quint32 i = 0; i < pieceCount; ++i) {
        const quint32 cpStart = u32(tbl, static_cast<int>(plcStart + i * 4));
        const quint32 cpEnd = u32(tbl, static_cast<int>(plcStart + (i + 1) * 4));
        if (cpEnd <= cpStart) continue;
        const quint32 charLen = cpEnd - cpStart;

        const quint32 pcdOff = pcdBase + i * 8;
        const quint32 fc = u32(tbl, static_cast<int>(pcdOff + 2));
        const bool isCompressedAnsi = (fc & 0x40000000u) != 0;
        const quint32 byteOff = isCompressedAnsi ? ((fc & 0x3FFFFFFFu) / 2) : (fc & 0x3FFFFFFFu);

        if (isCompressedAnsi) {
            if (byteOff < static_cast<quint32>(wd.size())) {
                const int avail = qMin<int>(static_cast<int>(charLen), wd.size() - static_cast<int>(byteOff));
                rawText += decodeCp1251(wd.constData() + byteOff, avail);
            }
        } else {
            if (byteOff < static_cast<quint32>(wd.size())) {
                const int availChars = qMin<int>(static_cast<int>(charLen), (wd.size() - static_cast<int>(byteOff)) / 2);
                const auto *p = reinterpret_cast<const unsigned char *>(wd.constData() + byteOff);
                for (int k = 0; k < availChars; ++k) {
                    const ushort u = static_cast<ushort>(p[k * 2] | (p[k * 2 + 1] << 8));
                    rawText.append(QChar(u));
                }
            }
        }
    }

    // Clean MS-DOC control characters and field instructions (0x13 .. 0x14 .. 0x15)
    QString clean;
    clean.reserve(rawText.size());
    int fieldDepth = 0;
    bool inFieldCode = false;
    for (int i = 0; i < rawText.size(); ++i) {
        const ushort ch = rawText[i].unicode();
        if (ch == 0x0013) { // Field begin
            fieldDepth++;
            inFieldCode = true;
            continue;
        }
        if (ch == 0x0014) { // Field separator -> display text begins
            inFieldCode = false;
            continue;
        }
        if (ch == 0x0015) { // Field end
            if (fieldDepth > 0) fieldDepth--;
            if (fieldDepth == 0) inFieldCode = false;
            continue;
        }
        if (inFieldCode) continue;

        if (ch == 0x000D || ch == 0x000B || ch == 0x000C) {
            clean.append('\n');
        } else if (ch == 0x0007) {
            // Table cell or row end
            if (i + 1 < rawText.size() && rawText[i + 1].unicode() == 0x0007) {
                clean.append('\n');
                ++i;
            } else {
                clean.append(QStringLiteral(" | "));
            }
        } else if (ch == 0x0009) {
            clean.append('\t');
        } else if (ch >= 0x0020 && ch != 0xFFFD && ch != 0xFFFF && ch != 0xFEFF) {
            clean.append(QChar(ch));
        }
    }

    static const QRegularExpression multiNl(R"(\n{3,})");
    clean.replace(multiNl, "\n\n");
    outText = clean.trimmed();
    if (outText.isEmpty()) {
        errOut = QStringLiteral("Не удалось извлечь текст из .doc (документ пуст или содержит только изображения).");
        return false;
    }
    return true;
}

#ifdef Q_OS_WIN
HRESULT comDispatchInvoke(IDispatch *disp, WORD flags, const wchar_t *name, VARIANT *result,
                          const QList<VARIANT> &argsInOrder = {})
{
    if (!disp) return E_POINTER;
    DISPID dispid = DISPID_UNKNOWN;
    LPOLESTR olName = const_cast<LPOLESTR>(name);
    HRESULT hr = disp->GetIDsOfNames(IID_NULL, &olName, 1, LOCALE_USER_DEFAULT, &dispid);
    if (FAILED(hr)) return hr;

    QVector<VARIANT> revArgs(argsInOrder.size());
    for (int i = 0; i < argsInOrder.size(); ++i) {
        revArgs[argsInOrder.size() - 1 - i] = argsInOrder[i];
    }

    DISPPARAMS dp{};
    dp.cArgs = static_cast<UINT>(revArgs.size());
    dp.rgvarg = revArgs.isEmpty() ? nullptr : revArgs.data();

    DISPID propPutId = DISPID_PROPERTYPUT;
    if (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) {
        dp.cNamedArgs = 1;
        dp.rgdispidNamedArgs = &propPutId;
    }

    EXCEPINFO excep{};
    UINT argErr = 0;
    hr = disp->Invoke(dispid, IID_NULL, LOCALE_USER_DEFAULT, flags, &dp, result, &excep, &argErr);
    if (excep.bstrSource) SysFreeString(excep.bstrSource);
    if (excep.bstrDescription) SysFreeString(excep.bstrDescription);
    if (excep.bstrHelpFile) SysFreeString(excep.bstrHelpFile);
    return hr;
}

// Converts Office documents via Microsoft Word/Excel COM on an isolated STA worker thread
// with a strict timeout so UI / VProject can never hang.
// targetFormat < 0 uses modern default: Word -> 16 (.docx), Excel -> 51 (.xlsx).
// For Word -> PDF pass targetFormat = 17 (wdFormatPDF); for Excel -> PDF pass targetFormat = 57 (ExportAsFixedFormat xlTypePDF=0).
// For saving back to legacy format pass targetFormat = 0 (.doc) or 56 (.xls).
static QSet<DWORD> snapshotProcessIdsByExe(const wchar_t *exeName)
{
    QSet<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                pids.insert(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

bool convertLegacyOfficeViaCom(const QString &srcPath, const QString &dstPath, bool isExcel,
                               QString *errOut, int targetFormat = -1, bool updateFields = false)
{
    struct SharedState {
        QSemaphore done;
        std::atomic<DWORD> spawnedPid{0};
        bool ok = false;
        QString err;
    };
    auto state = QSharedPointer<SharedState>::create();
    const QString srcNative = QDir::toNativeSeparators(QFileInfo(srcPath).absoluteFilePath());
    const QString dstNative = QDir::toNativeSeparators(QFileInfo(dstPath).absoluteFilePath());
    const int fmtCode = targetFormat >= 0 ? targetFormat : (isExcel ? 51 : 16);

    QThread *worker = QThread::create([state, srcNative, dstNative, isExcel, fmtCode, updateFields]() {
        const HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const bool needUninit = SUCCEEDED(initHr);

        CLSID clsid{};
        const wchar_t *progId = isExcel ? L"Excel.Application" : L"Word.Application";
        const wchar_t *exeName = isExcel ? L"EXCEL.EXE" : L"WINWORD.EXE";
        HRESULT hr = CLSIDFromProgID(progId, &clsid);
        if (FAILED(hr)) {
            state->err = isExcel ? QStringLiteral("Microsoft Excel не установлен.")
                                 : QStringLiteral("Microsoft Word не установлен.");
            if (needUninit) CoUninitialize();
            state->done.release();
            return;
        }

        const QSet<DWORD> beforePids = snapshotProcessIdsByExe(exeName);
        IDispatch *app = nullptr;
        hr = CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_IDispatch, reinterpret_cast<void **>(&app));
        if (FAILED(hr) || !app) {
            state->err = QStringLiteral("Не удалось запустить COM-сервер Microsoft Office.");
            if (needUninit) CoUninitialize();
            state->done.release();
            return;
        }

        // Capture ONLY the exact Office PID we spawned so timeout/cancel can clean it up without touching user's open Office!
        DWORD detectedPid = 0;
        if (isExcel) {
            VARIANT vHwnd;
            VariantInit(&vHwnd);
            if (SUCCEEDED(comDispatchInvoke(app, DISPATCH_PROPERTYGET, L"Hwnd", &vHwnd))) {
                HWND hwnd = nullptr;
                if (vHwnd.vt == VT_I4) hwnd = reinterpret_cast<HWND>(static_cast<intptr_t>(vHwnd.lVal));
                else if (vHwnd.vt == VT_I8) hwnd = reinterpret_cast<HWND>(static_cast<intptr_t>(vHwnd.llVal));
                if (hwnd) GetWindowThreadProcessId(hwnd, &detectedPid);
            }
        }
        if (detectedPid == 0) {
            const QSet<DWORD> afterPids = snapshotProcessIdsByExe(exeName);
            for (DWORD pid : afterPids) {
                if (!beforePids.contains(pid)) {
                    detectedPid = pid;
                    break;
                }
            }
        }
        state->spawnedPid.store(detectedPid, std::memory_order_release);

        auto makeBoolVar = [](bool v) -> VARIANT {
            VARIANT var;
            VariantInit(&var);
            var.vt = VT_BOOL;
            var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
            return var;
        };
        auto makeIntVar = [](long v) -> VARIANT {
            VARIANT var;
            VariantInit(&var);
            var.vt = VT_I4;
            var.lVal = v;
            return var;
        };
        auto makeBstrVar = [](const QString &s) -> VARIANT {
            VARIANT var;
            VariantInit(&var);
            var.vt = VT_BSTR;
            var.bstrVal = SysAllocString(reinterpret_cast<const OLECHAR *>(s.utf16()));
            return var;
        };

        // Visible = false, DisplayAlerts = 0/false, AutomationSecurity = 3 (ForceDisable macros)
        VARIANT vFalse = makeBoolVar(false);
        VARIANT vZero = makeIntVar(0);
        VARIANT vForceDisable = makeIntVar(3);
        comDispatchInvoke(app, DISPATCH_PROPERTYPUT, L"Visible", nullptr, {vFalse});
        comDispatchInvoke(app, DISPATCH_PROPERTYPUT, L"DisplayAlerts", nullptr, {isExcel ? vFalse : vZero});
        comDispatchInvoke(app, DISPATCH_PROPERTYPUT, L"AutomationSecurity", nullptr, {vForceDisable});

        VARIANT colRes;
        VariantInit(&colRes);
        hr = comDispatchInvoke(app, DISPATCH_PROPERTYGET, isExcel ? L"Workbooks" : L"Documents", &colRes);
        if (SUCCEEDED(hr) && colRes.vt == VT_DISPATCH && colRes.pdispVal) {
            IDispatch *collection = colRes.pdispVal;
            VARIANT vSrc = makeBstrVar(srcNative);
            VARIANT vDst = makeBstrVar(dstNative);
            VARIANT vTrue = makeBoolVar(true);
            VARIANT vDummyPwd = makeBstrVar(QStringLiteral(" "));
            VARIANT docRes;
            VariantInit(&docRes);

            if (isExcel) {
                // Workbooks.Open(Filename, UpdateLinks=0, ReadOnly=true)
                hr = comDispatchInvoke(collection, DISPATCH_METHOD, L"Open", &docRes, {vSrc, vZero, vTrue});
            } else {
                // Documents.Open(FileName, ConfirmConversions=false, ReadOnly=true, AddToRecentFiles=false, PasswordDocument=" ")
                hr = comDispatchInvoke(collection, DISPATCH_METHOD, L"Open", &docRes,
                                       {vSrc, vFalse, vTrue, vFalse, vDummyPwd});
            }

            if (SUCCEEDED(hr) && docRes.vt == VT_DISPATCH && docRes.pdispVal) {
                IDispatch *doc = docRes.pdispVal;
                if (isExcel) {
                    if (fmtCode == 57) {
                        // Workbook.ExportAsFixedFormat(Type=0 [xlTypePDF], Filename=vDst)
                        hr = comDispatchInvoke(doc, DISPATCH_METHOD, L"ExportAsFixedFormat", nullptr, {vZero, vDst});
                    } else {
                        VARIANT vFmt = makeIntVar(fmtCode); // 51 = xlOpenXMLWorkbook (.xlsx), 56 = xlExcel8 (.xls)
                        hr = comDispatchInvoke(doc, DISPATCH_METHOD, L"SaveAs", nullptr, {vDst, vFmt});
                    }
                    comDispatchInvoke(doc, DISPATCH_METHOD, L"Close", nullptr, {vFalse});
                } else {
                    if (updateFields || fmtCode == 17) {
                        // Update body fields, TablesOfContents, and all section headers/footers (PAGE/NUMPAGES/DOCPROPERTY)
                        VARIANT flds;
                        VariantInit(&flds);
                        if (SUCCEEDED(comDispatchInvoke(doc, DISPATCH_PROPERTYGET, L"Fields", &flds)) &&
                            flds.vt == VT_DISPATCH && flds.pdispVal) {
                            comDispatchInvoke(flds.pdispVal, DISPATCH_METHOD, L"Update", nullptr, {});
                            flds.pdispVal->Release();
                        }
                        VARIANT tocs;
                        VariantInit(&tocs);
                        if (SUCCEEDED(comDispatchInvoke(doc, DISPATCH_PROPERTYGET, L"TablesOfContents", &tocs)) &&
                            tocs.vt == VT_DISPATCH && tocs.pdispVal) {
                            VARIANT cnt;
                            VariantInit(&cnt);
                            if (SUCCEEDED(comDispatchInvoke(tocs.pdispVal, DISPATCH_PROPERTYGET, L"Count", &cnt)) && cnt.vt == VT_I4) {
                                for (long ti = 1; ti <= cnt.lVal; ++ti) {
                                    VARIANT toc;
                                    VariantInit(&toc);
                                    if (SUCCEEDED(comDispatchInvoke(tocs.pdispVal, DISPATCH_METHOD, L"Item", &toc, {makeIntVar(ti)})) &&
                                        toc.vt == VT_DISPATCH && toc.pdispVal) {
                                        comDispatchInvoke(toc.pdispVal, DISPATCH_METHOD, L"Update", nullptr, {});
                                        toc.pdispVal->Release();
                                    }
                                }
                            }
                            tocs.pdispVal->Release();
                        }
                        VARIANT secs;
                        VariantInit(&secs);
                        if (SUCCEEDED(comDispatchInvoke(doc, DISPATCH_PROPERTYGET, L"Sections", &secs)) &&
                            secs.vt == VT_DISPATCH && secs.pdispVal) {
                            VARIANT sCnt;
                            VariantInit(&sCnt);
                            if (SUCCEEDED(comDispatchInvoke(secs.pdispVal, DISPATCH_PROPERTYGET, L"Count", &sCnt)) && sCnt.vt == VT_I4) {
                                const wchar_t *hfProps[2] = {L"Headers", L"Footers"};
                                for (long si = 1; si <= sCnt.lVal; ++si) {
                                    VARIANT sec;
                                    VariantInit(&sec);
                                    if (SUCCEEDED(comDispatchInvoke(secs.pdispVal, DISPATCH_METHOD, L"Item", &sec, {makeIntVar(si)})) &&
                                        sec.vt == VT_DISPATCH && sec.pdispVal) {
                                        for (const wchar_t *hfProp : hfProps) {
                                            VARIANT hfs;
                                            VariantInit(&hfs);
                                            if (SUCCEEDED(comDispatchInvoke(sec.pdispVal, DISPATCH_PROPERTYGET, hfProp, &hfs)) &&
                                                hfs.vt == VT_DISPATCH && hfs.pdispVal) {
                                                for (long hi = 1; hi <= 3; ++hi) {
                                                    VARIANT hf;
                                                    VariantInit(&hf);
                                                    if (SUCCEEDED(comDispatchInvoke(hfs.pdispVal, DISPATCH_METHOD, L"Item", &hf, {makeIntVar(hi)})) &&
                                                        hf.vt == VT_DISPATCH && hf.pdispVal) {
                                                        VARIANT rng;
                                                        VariantInit(&rng);
                                                        if (SUCCEEDED(comDispatchInvoke(hf.pdispVal, DISPATCH_PROPERTYGET, L"Range", &rng)) &&
                                                            rng.vt == VT_DISPATCH && rng.pdispVal) {
                                                            VARIANT rflds;
                                                            VariantInit(&rflds);
                                                            if (SUCCEEDED(comDispatchInvoke(rng.pdispVal, DISPATCH_PROPERTYGET, L"Fields", &rflds)) &&
                                                                rflds.vt == VT_DISPATCH && rflds.pdispVal) {
                                                                comDispatchInvoke(rflds.pdispVal, DISPATCH_METHOD, L"Update", nullptr, {});
                                                                rflds.pdispVal->Release();
                                                            }
                                                            rng.pdispVal->Release();
                                                        }
                                                        hf.pdispVal->Release();
                                                    }
                                                }
                                                hfs.pdispVal->Release();
                                            }
                                        }
                                        sec.pdispVal->Release();
                                    }
                                }
                            }
                            secs.pdispVal->Release();
                        }
                    }

                    VARIANT vFmt = makeIntVar(fmtCode); // 16 = .docx, 17 = .pdf, 0 = .doc
                    hr = comDispatchInvoke(doc, DISPATCH_METHOD, L"SaveAs2", nullptr, {vDst, vFmt});
                    if (FAILED(hr)) {
                        hr = comDispatchInvoke(doc, DISPATCH_METHOD, L"SaveAs", nullptr, {vDst, vFmt});
                    }
                    comDispatchInvoke(doc, DISPATCH_METHOD, L"Close", nullptr, {vZero});
                }
                if (SUCCEEDED(hr) && QFileInfo::exists(dstNative)) {
                    state->ok = true;
                } else {
                    state->err = QStringLiteral("Office COM не смог сохранить конвертированный файл (HRESULT 0x%1).")
                                     .arg(static_cast<unsigned long>(hr), 8, 16, QChar('0'));
                }
                doc->Release();
            } else {
                state->err = QStringLiteral("Office COM не смог открыть файл (возможно, защищён паролем или повреждён).");
            }

            VariantClear(&vSrc);
            VariantClear(&vDst);
            VariantClear(&vDummyPwd);
            collection->Release();
        } else {
            state->err = QStringLiteral("Не удалось получить коллекцию документов Office COM.");
        }

        if (isExcel) {
            comDispatchInvoke(app, DISPATCH_METHOD, L"Quit", nullptr, {});
        } else {
            comDispatchInvoke(app, DISPATCH_METHOD, L"Quit", nullptr, {vZero});
        }
        app->Release();
        if (needUninit) CoUninitialize();
        state->done.release();
    });

    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();

    const int timeoutMs = (fmtCode == 17 || fmtCode == 57) ? 45000 : 25000;
    const auto semRes = AiToolCancellation::waitForSemaphore(state->done, timeoutMs);
    if (semRes != AiProcWaitResult::Finished) {
        // Terminate ONLY the hidden COM process we spawned so no zombie WINWORD/EXCEL remains locking files
        const DWORD orphanPid = state->spawnedPid.load(std::memory_order_acquire);
        if (orphanPid != 0) {
            HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, orphanPid);
            if (hProc) {
                TerminateProcess(hProc, 1);
                CloseHandle(hProc);
            }
        }
        if (errOut) {
            *errOut = (semRes == AiProcWaitResult::Cancelled)
                ? QStringLiteral("Конвертация через Microsoft Office остановлена пользователем.")
                : QStringLiteral("Превышено время ожидания конвертации через Microsoft Office.");
        }
        return false;
    }
    if (!state->ok && errOut) *errOut = state->err;
    return state->ok;
}
#endif

QString findLibreOfficeSoffice()
{
    const QStringList candidates = {
        QStringLiteral("C:/Program Files/LibreOffice/program/soffice.exe"),
        QStringLiteral("C:/Program Files (x86)/LibreOffice/program/soffice.exe"),
        QStandardPaths::findExecutable(QStringLiteral("soffice"))
    };
    for (const QString &c : candidates) {
        if (!c.isEmpty() && QFileInfo::exists(c)) return c;
    }
    return {};
}

bool convertOfficeToPdfViaLibreOffice(const QString &srcPath, const QString &dstPdfPath, QString *errOut)
{
    const QString soffice = findLibreOfficeSoffice();
    if (soffice.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("LibreOffice (soffice) не найден.");
        return false;
    }
    const QString targetDir = QFileInfo(dstPdfPath).absolutePath();
    QDir().mkpath(targetDir);
    // LibreOffice names the file after the source: in the target folder it could replace a PDF of the user.
    const QTemporaryDir ownDir(targetDir + QStringLiteral("/.aicore_pdf_XXXXXX"));
    if (!ownDir.isValid()) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать временный каталог в %1.").arg(targetDir);
        return false;
    }
    const QString outDir = ownDir.path();
    QProcess proc;
    proc.start(soffice, QStringList{
        QStringLiteral("--headless"),
        QStringLiteral("--norestore"),
        QStringLiteral("--convert-to"), QStringLiteral("pdf"),
        QStringLiteral("--outdir"), QDir::toNativeSeparators(outDir),
        QDir::toNativeSeparators(QFileInfo(srcPath).absoluteFilePath())
    });
    const auto w = AiToolCancellation::waitForProcess(proc, 45000);
    if (w != AiProcWaitResult::Finished) {
        if (errOut) *errOut = QStringLiteral("Превышено время ожидания LibreOffice при экспорте PDF.");
        return false;
    }
    const QString produced = outDir + QStringLiteral("/") + QFileInfo(srcPath).completeBaseName() + QStringLiteral(".pdf");
    if (!QFileInfo::exists(produced)) {
        if (errOut) *errOut = QStringLiteral("LibreOffice не создал PDF-файл.");
        return false;
    }
    return AiFileBoundaryPolicy::atomicReplaceFile(produced, dstPdfPath, true, errOut);
}

QImage compositeOnWhite(const QImage &src)
{
    if (src.isNull()) return {};
    if (!src.hasAlphaChannel()) {
        return src.format() == QImage::Format_RGB888 ? src : src.convertToFormat(QImage::Format_RGB888);
    }
    QImage out(src.size(), QImage::Format_RGB888);
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(0, 0, src);
    p.end();
    return out;
}

QImage renderPdfPageImage(QPdfDocument &pdf, int pageIndex, int maxDimPx)
{
    QSizeF ptSize = pdf.pagePointSize(pageIndex);
    if (!ptSize.isValid() || ptSize.width() <= 0 || ptSize.height() <= 0) {
        ptSize = QSizeF(595.0, 842.0); // A4 fallback
    }
    const double scale = static_cast<double>(maxDimPx) / qMax(ptSize.width(), ptSize.height());
    const QSize targetSize(qMax(100, static_cast<int>(ptSize.width() * scale)),
                           qMax(100, static_cast<int>(ptSize.height() * scale)));
    return compositeOnWhite(pdf.render(pageIndex, targetSize));
}

QString encodeImageToJpegDataUrl(const QImage &src, int maxDimPx = 1536, int quality = 82)
{
    if (src.isNull()) return {};
    QImage img = compositeOnWhite(src);
    if (img.width() > maxDimPx || img.height() > maxDimPx) {
        img = img.scaled(maxDimPx, maxDimPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "JPEG", quality) || bytes.isEmpty()) {
        return {};
    }
    return QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(bytes.toBase64());
}

int countNonWhitespace(const QString &s)
{
    int n = 0;
    for (const QChar ch : s) {
        if (!ch.isSpace()) ++n;
    }
    return n;
}

bool isRasterImageExt(const QString &ext)
{
    static const QSet<QString> kImgExts{
        "png", "jpg", "jpeg", "bmp", "tif", "tiff", "webp", "gif"
    };
    return kImgExts.contains(ext);
}

} // namespace

QJsonObject AiCadOfficeEngine::makeOk(const QJsonValue &result)
{
    return QJsonObject{{"ok", true}, {"result", result}};
}

QJsonObject AiCadOfficeEngine::makeError(const QString &message)
{
    return QJsonObject{{"ok", false}, {"error", message}};
}

QString AiCadOfficeEngine::defaultTempDir()
{
    auto *host = AiHostRegistry::host();
    QString base = host->tempDataDir();
    if (base.isEmpty()) {
        base = QDir::tempPath() + QLatin1Char('/') + host->appIdentity().tempSubdir + QLatin1Char('/');
    }
    if (!base.endsWith('/') && !base.endsWith('\\')) {
        base += '/';
    }
    QDir().mkpath(base);
    return base;
}

QString AiCadOfficeEngine::xmlEscape(const QString &s)
{
    QString r = AiExcelCellText::cleanXml(s); // control characters make an XML file unreadable
    r.replace("&", "&amp;");
    r.replace("<", "&lt;");
    r.replace(">", "&gt;");
    r.replace("\"", "&quot;");
    r.replace("'", "&apos;");
    return r;
}

bool AiCadOfficeEngine::writeStoreZip(const QString &zipPath, const QList<QPair<QString, QByteArray>> &entries)
{
    QFileInfo fi(zipPath);
    QDir().mkpath(fi.absolutePath());

    // Valid DOS timestamp (current local time) so Office/7-Zip/strict validators never reject 0 date
    const QDateTime now = QDateTime::currentDateTime();
    const QDate d = now.date();
    const QTime t = now.time();
    const quint16 dosDate = static_cast<quint16>(
        (qBound(0, d.year() - 1980, 127) << 9) | ((d.month() & 0x0F) << 5) | (d.day() & 0x1F));
    const quint16 dosTime = static_cast<quint16>(
        ((t.hour() & 0x1F) << 11) | ((t.minute() & 0x3F) << 5) | ((t.second() / 2) & 0x1F));

    QByteArray out;
    QByteArray centralDir;
    quint16 count = 0;

    for (const auto &entry : entries) {
        const QByteArray nameUtf8 = entry.first.toUtf8();
        const QByteArray &data = entry.second;
        const quint32 crc = crc32Of(data);
        const quint32 uncompSize = static_cast<quint32>(data.size());
        const quint32 localOffset = static_cast<quint32>(out.size());

        // Use RFC 1951 DEFLATE (method=8) via Qt's built-in zlib qCompress for compressible XML/text parts
        // (cuts OOXML .docx/.xlsx sizes by 5-10x!); keep STORE (0) for tiny/already-compressed media files.
        quint16 method = 0;
        QByteArray payload = data;
        const QString nameLow = entry.first.toLower();
        const bool alreadyCompressed =
            nameLow.endsWith(QStringLiteral(".png")) || nameLow.endsWith(QStringLiteral(".jpg")) ||
            nameLow.endsWith(QStringLiteral(".jpeg")) || nameLow.endsWith(QStringLiteral(".webp")) ||
            nameLow.endsWith(QStringLiteral(".zip"));
        if (!alreadyCompressed && data.size() >= 64) {
            const QByteArray z = qCompress(data, 6);
            // qCompress format: [4-byte big-endian orig len][2-byte zlib header][raw deflate][4-byte adler32]
            if (z.size() > 10) {
                const QByteArray rawDeflate = z.mid(6, z.size() - 10);
                if (rawDeflate.size() < data.size()) {
                    payload = rawDeflate;
                    method = 8; // DEFLATE
                }
            }
        }
        const quint32 compSize = static_cast<quint32>(payload.size());

        // Local file header
        appendLe32(out, 0x04034B50u);
        appendLe16(out, 20);          // version needed (2.0 supports DEFLATE)
        appendLe16(out, 0x0800);      // UTF-8 filename flag
        appendLe16(out, method);
        appendLe16(out, dosTime);
        appendLe16(out, dosDate);
        appendLe32(out, crc);
        appendLe32(out, compSize);
        appendLe32(out, uncompSize);
        appendLe16(out, static_cast<quint16>(nameUtf8.size()));
        appendLe16(out, 0);           // extra len
        out.append(nameUtf8);
        out.append(payload);

        // Central directory header
        appendLe32(centralDir, 0x02014B50u);
        appendLe16(centralDir, 20);   // version made by
        appendLe16(centralDir, 20);   // version needed
        appendLe16(centralDir, 0x0800);
        appendLe16(centralDir, method);
        appendLe16(centralDir, dosTime);
        appendLe16(centralDir, dosDate);
        appendLe32(centralDir, crc);
        appendLe32(centralDir, compSize);
        appendLe32(centralDir, uncompSize);
        appendLe16(centralDir, static_cast<quint16>(nameUtf8.size()));
        appendLe16(centralDir, 0);    // extra len
        appendLe16(centralDir, 0);    // comment len
        appendLe16(centralDir, 0);    // disk number
        appendLe16(centralDir, 0);    // internal attr
        appendLe32(centralDir, 0);    // external attr
        appendLe32(centralDir, localOffset);
        centralDir.append(nameUtf8);
        count++;
    }

    const quint32 cdOffset = static_cast<quint32>(out.size());
    out.append(centralDir);

    // End of central directory
    appendLe32(out, 0x06054B50u);
    appendLe16(out, 0);
    appendLe16(out, 0);
    appendLe16(out, count);
    appendLe16(out, count);
    appendLe32(out, static_cast<quint32>(centralDir.size()));
    appendLe32(out, cdOffset);
    appendLe16(out, 0);

    return AiFileBoundaryPolicy::writeFileAtomic(zipPath, out);
}

bool AiCadOfficeEngine::extractZipToDir(const QString &zipPath, const QString &destDir, QString *errOut)
{
    return AiOoxmlArchive::extractZipToDir(zipPath, destDir, errOut);
}

bool AiCadOfficeEngine::packDirToStoreZip(const QString &srcDir, const QString &zipPath)
{
    QDir base(srcDir);
    QList<QPair<QString, QByteArray>> entries;
    QDirIterator it(srcDir, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString absPath = it.next();
        QString relPath = base.relativeFilePath(absPath);
        relPath.replace('\\', '/');
        QFile f(absPath);
        if (!f.open(QIODevice::ReadOnly)) {
            return false;
        }
        entries.append({relPath, f.readAll()});
        f.close();
    }
    return writeStoreZip(zipPath, entries);
}

/// Text for a part that the main Word document refers to and the file does not contain, or an empty string when nothing is lost.
static QString lostWordPart(const QString &relType, const QString &partPath)
{
    static const QHash<QString, QString> names{
        {QStringLiteral("header"), QStringLiteral("верхний колонтитул")}, {QStringLiteral("footer"), QStringLiteral("нижний колонтитул")},
        {QStringLiteral("footnotes"), QStringLiteral("сноски")}, {QStringLiteral("endnotes"), QStringLiteral("концевые сноски")},
        {QStringLiteral("comments"), QStringLiteral("примечания")}, {QStringLiteral("image"), QStringLiteral("рисунок")},
        {QStringLiteral("chart"), QStringLiteral("диаграмма")}};
    const QString name = names.value(relType.section(QLatin1Char('/'), -1));
    if (name.isEmpty()) return QString();
    return QStringLiteral("Файл повреждён: в нём отсутствует %1 (%2), это содержимое потеряно.").arg(name, partPath);
}

QJsonObject AiCadOfficeEngine::readDocumentContent(const QJsonObject &args)
{
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Чтение документа остановлено пользователем."));
    }
    const int origPlotId = args.value("_orig_plot_id").toInt(0);
    const int plotId = args.value("plot_id").toInt(0);
    const int reportedPlotId = (plotId > 0) ? plotId : origPlotId;
    QString filePath = args.value("file_path").toString().trimmed();
    const int offsetChars = qMax(0, args.value("offset_chars").toInt(0));
    const bool fullRead = args.value("full_read").toBool(false) || (args.contains("max_chars") && args.value("max_chars").toInt(24000) <= 0);
    const int maxChars = fullRead
        ? 2000000
        : qBound(100, args.value("max_chars").toInt(24000), 50000);

    bool cleanupFile = false;
    QString ext;
    QString docTitle = args.value("_plot_title").toString().trimmed();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    if (plotId > 0) {
        auto *host = AiHostRegistry::host();
        AiHostDocumentInfo docInfo;
        if (!host->getDocumentInfo(plotId, docInfo)) {
            return makeError(QString("Документ #%1 не найден.").arg(plotId));
        }
        ext = docInfo.extension.trimmed().toLower();
        while (ext.startsWith('.')) ext.remove(0, 1);
        if (ext == QStringLiteral("dwg") || ext == QStringLiteral("dxf")) {
            return AiDwgEngine::inspectDwg(args);
        }
        docTitle = docInfo.displayTitle.trimmed();
        if (docTitle.isEmpty()) {
            const QString nTop = docInfo.nameTop.trimmed();
            const QString nBot = docInfo.name.trimmed();
            if (!nTop.isEmpty() && !nBot.isEmpty() && nTop.compare(nBot, Qt::CaseInsensitive) != 0) {
                docTitle = nTop + QStringLiteral(" / ") + nBot;
            } else {
                docTitle = !nBot.isEmpty() ? nBot : nTop;
            }
        }
        if (ext.isEmpty()) ext = "bin";
        filePath = defaultTempDir() + QString("read_%1_%2.%3").arg(uid).arg(plotId).arg(ext);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, filePath, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QString("Не удалось скачать файл документа #%1 из хранилища.").arg(plotId) : dlErr);
        }
        cleanupFile = true;
    } else {
        if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
            return makeError(QString("Файл не найден: %1").arg(filePath));
        }
        ext = QFileInfo(filePath).suffix().toLower();
        if (ext == QStringLiteral("dwg") || ext == QStringLiteral("dxf")) {
            return AiDwgEngine::inspectDwg(args);
        }
        if (docTitle.isEmpty()) docTitle = QFileInfo(filePath).fileName();
    }

    QString convertedTempPath;
    auto cleanup = [&]() {
        if (cleanupFile && !filePath.isEmpty()) QFile::remove(filePath);
        if (!convertedTempPath.isEmpty()) QFile::remove(convertedTempPath);
    };

    // Detect real file container by magic bytes (many legacy ".doc" files in archives are actually RTF or DOCX)
    QByteArray magic;
    {
        QFile mf(filePath);
        if (mf.open(QIODevice::ReadOnly)) {
            magic = mf.read(16);
            mf.close();
        }
    }
    const bool isZipMagic = magic.startsWith("PK\x03\x04");
    const bool isRtfMagic = magic.trimmed().startsWith("{\\rtf");
    const QString origExt = ext;
    QString effectiveExt = ext;
    QString parseEngine;

    if (isRtfMagic || effectiveExt == "rtf") {
        effectiveExt = "rtf";
    } else if (isZipMagic && (effectiveExt == "doc" || effectiveExt == "docm" || effectiveExt == "dotx" || effectiveExt == "dotm")) {
        effectiveExt = "docx";
        parseEngine = "zip_docx_autodetected";
    } else if (isZipMagic && (effectiveExt == "xls" || effectiveExt == "xlsm")) {
        effectiveExt = "xlsx";
        parseEngine = "zip_xlsx_autodetected";
    }

    // 0a. RTF (.rtf or .doc saved as RTF)
    if (effectiveExt == "rtf") {
        QFile rf(filePath);
        if (!rf.open(QIODevice::ReadOnly)) {
            cleanup();
            return makeError("Не удалось открыть RTF-документ.");
        }
        const QByteArray rtf = rf.readAll();
        if (!rtf.trimmed().startsWith("{\\rtf")) {
            cleanup();
            return makeError(QStringLiteral("Файл не является документом RTF или повреждено его начало. Текст не прочитан."));
        }
        bool cutOff = false;
        const QString fullText = extractRtfText(rtf, &cutOff);
        rf.close();
        cleanup();
        const QString slice = fullText.mid(offsetChars, maxChars);
        const bool truncated = (offsetChars + slice.size()) < fullText.size();
        QJsonObject out{
            {"plot_id", reportedPlotId},
            {"title", docTitle},
            {"format", "rtf"},
            {"source_extension", origExt},
            {"engine", "cpp_rtf_parser"},
            {"offset_chars", offsetChars},
            {"returned_chars", slice.size()},
            {"total_chars", fullText.size()},
            {"truncated", truncated},
            {"text", slice}
        };
        if (cutOff) out.insert("warnings", QJsonArray{QStringLiteral("Файл RTF обрывается: конец документа отсутствует, прочитан только текст до обрыва.")});
        if (truncated) out.insert("next_offset", offsetChars + slice.size());
        return makeOk(out);
    }

    // 0b. Legacy Word 97-2003 binary (.doc): convert via Microsoft Word COM -> .docx for full table/header fidelity,
    // with instant zero-dependency pure C++ OLE2 Piece-Table fallback if Word is unavailable.
    if (effectiveExt == "doc") {
        QString comErr;
#ifdef Q_OS_WIN
        const QString tmpDocx = defaultTempDir() + QString("conv_%1.docx").arg(uid);
        if (convertLegacyOfficeViaCom(filePath, tmpDocx, false, &comErr)) {
            convertedTempPath = tmpDocx;
            effectiveExt = "docx";
            parseEngine = "word_com_to_docx";
        }
#endif
        if (effectiveExt == "doc") {
            QFile df(filePath);
            if (!df.open(QIODevice::ReadOnly)) {
                cleanup();
                return makeError("Не удалось открыть файл .doc.");
            }
            const QByteArray raw = df.readAll();
            df.close();

            QString extracted;
            QString oleErr;
            if (!extractLegacyDocTextOle2(raw, extracted, oleErr)) {
                cleanup();
                return makeError(QString("Не удалось прочитать бинарный .doc: %1%2")
                                     .arg(oleErr, comErr.isEmpty() ? QString() : QString(" (Word COM: %1)").arg(comErr)));
            }
            cleanup();
            const QString slice = extracted.mid(offsetChars, maxChars);
            const bool truncated = (offsetChars + slice.size()) < extracted.size();
            QJsonObject out{
                {"plot_id", reportedPlotId},
                {"title", docTitle},
                {"format", "doc"},
                {"engine", "cpp_ole2_piece_table"},
                {"offset_chars", offsetChars},
                {"returned_chars", slice.size()},
                {"total_chars", extracted.size()},
                {"truncated", truncated},
                {"text", slice}
            };
            if (truncated) out.insert("next_offset", offsetChars + slice.size());
            return makeOk(out);
        }
    }

    // 0c. Legacy Excel 97-2003 binary (.xls): convert via Microsoft Excel COM -> .xlsx
    if (effectiveExt == "xls") {
        QString comErr;
#ifdef Q_OS_WIN
        const QString tmpXlsx = defaultTempDir() + QString("conv_%1.xlsx").arg(uid);
        if (convertLegacyOfficeViaCom(filePath, tmpXlsx, true, &comErr)) {
            convertedTempPath = tmpXlsx;
            effectiveExt = "xlsx";
            parseEngine = "excel_com_to_xlsx";
        }
#endif
        if (effectiveExt == "xls") {
            cleanup();
            return makeError(QString("Не удалось прочитать старый бинарный .xls без конвертации в .xlsx (%1). "
                                     "Пересохраните файл в .xlsx или убедитесь, что на ПК установлен Microsoft Excel.")
                                 .arg(comErr.isEmpty() ? QStringLiteral("Excel COM недоступен") : comErr));
        }
    }

    const QString activePath = convertedTempPath.isEmpty() ? filePath : convertedTempPath;

    // 1. Word (.docx / converted .doc)
    if (effectiveExt == "docx") {
        AiWordDocumentModel docModel;
        QString err;
        if (!AiWordDocumentModel::loadFromFile(activePath, docModel, &err, AiOoxmlArchive::effectiveDefaultLimits())) {
            cleanup();
            return makeError(err);
        }

        QJsonArray paragraphs;
        QJsonArray tables;
        QJsonArray orderedBlocks;
        int seenChars = 0;
        int returnedChars = 0;
        int nextOffsetChars = offsetChars;
        bool truncated = false;

        // external addresses behind the text of links
        auto addLinks = [](QJsonObject &item, const QList<AiWordBlock> &blocks) {
            QJsonArray links;
            std::function<void(const QList<AiWordBlock> &)> walk = [&](const QList<AiWordBlock> &list) {
                for (const AiWordBlock &b : list) {
                    if (b.kind == AiWordBlock::Kind::Paragraph) for (const auto &l : b.paragraph.links) links.append(QJsonObject{{"text", l.first}, {"target", l.second}});
                    if (b.kind == AiWordBlock::Kind::Table) for (const AiWordTableRow &r : b.table.rows) for (const AiWordTableCell &c : r.cells) walk(c.blocks);
                    walk(b.sdtBlocks);
                }
            };
            walk(blocks);
            if (!links.isEmpty()) item.insert(QStringLiteral("links"), links);
        };
        // merged cells that begin in the given rows; columns are counted on the table grid
        auto mergedCells = [](const AiWordTable &table, int fromRow, int toRow) {
            QJsonArray out;
            for (int r = fromRow; r < toRow; ++r) {
                for (const AiWordTableCell &c : table.rows.at(r).cells) {
                    if (c.vMerge == QLatin1String("continue")) continue;
                    int down = 1;
                    for (int k = r + 1; c.vMerge == QLatin1String("restart") && k < table.rows.size(); ++k) {
                        const auto &below = table.rows.at(k).cells;
                        if (!std::any_of(below.begin(), below.end(), [&](const AiWordTableCell &b) { return b.gridCol == c.gridCol && b.vMerge == QLatin1String("continue"); })) break;
                        ++down;
                    }
                    if (c.gridSpan > 1 || down > 1) out.append(QJsonObject{{"row", r}, {"grid_col", c.gridCol}, {"col_span", c.gridSpan}, {"row_span", down}});
                }
            }
            return out;
        };

        std::function<void(const QList<AiWordBlock> &)> appendBlocks = [&](const QList<AiWordBlock> &blocks) {
            for (const AiWordBlock &blk : blocks) {
                if (AiToolCancellation::isCancelled()) {
                    return;
                }
                if (blk.kind == AiWordBlock::Kind::Paragraph) {
                    const QString txt = blk.paragraph.readable.trimmed();
                    if (txt.isEmpty()) continue;
                    const int itemLen = txt.size();
                    if (seenChars + itemLen > offsetChars) {
                        if (returnedChars < maxChars) {
                            const int skip = qMax(0, offsetChars - seenChars);
                            const QString part = txt.mid(skip, maxChars - returnedChars);
                            paragraphs.append(part);
                            QJsonObject item{
                                {"type", QStringLiteral("paragraph")},
                                {"text", part},
                                {"section_index", blk.sectionIndex},
                                {"parent_heading", blk.parentHeadingText},
                                {"block_path", blk.paragraph.locator.blockPath}
                            };
                            if (!blk.paragraph.numberText.isEmpty()) item.insert(QStringLiteral("number"), blk.paragraph.numberText);
                            if (!blk.paragraph.hiddenTexts.isEmpty()) item.insert(QStringLiteral("hidden_text"), QJsonArray::fromStringList(blk.paragraph.hiddenTexts));
                            addLinks(item, {blk});
                            orderedBlocks.append(item);
                            returnedChars += part.size();
                            nextOffsetChars = seenChars + skip + part.size();
                            if (skip + part.size() < itemLen) truncated = true;
                        } else {
                            truncated = true;
                        }
                    }
                    seenChars += itemLen;
                } else if (blk.kind == AiWordBlock::Kind::Table) {
                    QJsonArray tblRows;
                    int firstRow = -1, rowNo = -1;
                    for (const AiWordTableRow &row : blk.table.rows) {
                        ++rowNo;
                        QJsonArray rowCells;
                        int rowLen = 0;
                        for (const AiWordTableCell &cell : row.cells) {
                            const QString joined = cell.readableText().trimmed();
                            rowCells.append(joined);
                            rowLen += joined.size();
                        }
                        const int effRowLen = qMax(1, rowLen);
                        if (seenChars + effRowLen > offsetChars) {
                            if (returnedChars < maxChars) {
                                if (firstRow < 0) firstRow = rowNo;
                                tblRows.append(rowCells);
                                returnedChars += effRowLen;
                                nextOffsetChars = seenChars + effRowLen;
                            } else {
                                truncated = true;
                            }
                        }
                        seenChars += effRowLen;
                    }
                    if (!tblRows.isEmpty()) {
                        tables.append(tblRows);
                        QJsonObject item{
                            {"type", QStringLiteral("table")},
                            {"rows", tblRows},
                            {"table_index", blk.table.tableIndex},
                            {"section_index", blk.table.sectionIndex},
                            {"parent_heading", blk.table.parentHeadingText},
                            {"block_path", blk.table.locator.blockPath}
                        };
                        const QJsonArray merged = mergedCells(blk.table, firstRow, firstRow + int(tblRows.size()));
                        if (!merged.isEmpty()) item.insert(QStringLiteral("merged_cells"), merged);
                        if (firstRow > 0) item.insert(QStringLiteral("first_row"), firstRow);
                        if (tblRows.size() < blk.table.rows.size()) item.insert(QStringLiteral("rows_in_table"), int(blk.table.rows.size()));
                        addLinks(item, {blk});
                        orderedBlocks.append(item);
                    }
                } else if (blk.kind == AiWordBlock::Kind::ContentControl) {
                    appendBlocks(blk.sdtBlocks);
                }
            }
        };

        appendBlocks(docModel.mainBody.blocks);
        if (AiToolCancellation::isCancelled()) {
            cleanup();
            return makeError(QStringLiteral("Чтение документа остановлено пользователем."));
        }

        // Headers / footers / notes (included on first chunk) and unsupported parts detection
        QJsonArray headersFooters;
        QJsonArray footnotesJson;
        QJsonArray endnotesJson;
        QJsonArray commentsJson;
        QJsonArray unsupportedParts;
        {
            if (offsetChars == 0) {
                auto appendHfList = [&](const QList<AiWordPartModel> &list) {
                    for (const AiWordPartModel &pm : list) {
                        QStringList lines;
                        for (const AiWordBlock &b : pm.blocks) {
                            const QString t = b.readableText().trimmed();
                            if (!t.isEmpty()) lines.append(t);
                        }
                        if (!lines.isEmpty()) {
                            const QString shortName = pm.partPath.startsWith(QStringLiteral("word/"), Qt::CaseInsensitive)
                                                          ? pm.partPath.mid(5)
                                                          : pm.partPath;
                            headersFooters.append(QJsonObject{
                                {"part", shortName},
                                {"role", pm.partRole},
                                {"text", lines.join(QStringLiteral(" | "))}
                            });
                        }
                    }
                };
                appendHfList(docModel.headers);
                appendHfList(docModel.footers);

                for (const AiWordNote &fn : docModel.footnotes) {
                    footnotesJson.append(fn.toJson());
                }
                for (const AiWordNote &en : docModel.endnotes) {
                    endnotesJson.append(en.toJson());
                }
                AiWordReviewInventory review;
                if (!docModel.comments.isEmpty() && AiWordReviewEngine::inspectReviewItems(activePath, review)) {
                    for (const AiWordCommentThreadItem &c : review.comments) {
                        QJsonObject o{{"id", c.id}, {"author", c.author}, {"date", c.date}, {"text", c.text}, {"anchored_text", c.anchoredText.left(300)}, {"resolved", c.resolved}};
                        if (!c.parentId.isEmpty()) o.insert(QStringLiteral("reply_to"), c.parentId);
                        commentsJson.append(o);
                    }
                }
            }

            if (!docModel.comments.isEmpty() ||
                std::any_of(docModel.packageAudit.parts.constBegin(), docModel.packageAudit.parts.constEnd(),
                            [](const AiOoxmlPartInfo &p) {
                                return p.partPath.compare(QStringLiteral("word/comments.xml"), Qt::CaseInsensitive) == 0;
                            })) {
                unsupportedParts.append(QStringLiteral("word/comments.xml"));
            }
            for (const AiOoxmlPartInfo &p : docModel.packageAudit.parts) {
                if (p.partPath.startsWith(QStringLiteral("word/charts/"), Qt::CaseInsensitive) &&
                    !unsupportedParts.contains(QStringLiteral("word/charts"))) {
                    unsupportedParts.append(QStringLiteral("word/charts"));
                }
                if (p.partPath.startsWith(QStringLiteral("word/diagrams/"), Qt::CaseInsensitive) &&
                    !unsupportedParts.contains(QStringLiteral("word/diagrams"))) {
                    unsupportedParts.append(QStringLiteral("word/diagrams"));
                }
                if ((p.partPath.startsWith(QStringLiteral("word/embeddings/"), Qt::CaseInsensitive) ||
                     p.partPath.startsWith(QStringLiteral("word/activeX/"), Qt::CaseInsensitive)) &&
                    !unsupportedParts.contains(QStringLiteral("word/embeddings"))) {
                    unsupportedParts.append(QStringLiteral("word/embeddings"));
                }
            }
            if (docModel.unsupportedFeatures.contains(QStringLiteral("omml_math")) &&
                !unsupportedParts.contains(QStringLiteral("omml_math"))) {
                unsupportedParts.append(QStringLiteral("omml_math"));
            }
        }

        if (truncated && nextOffsetChars <= offsetChars) {
            nextOffsetChars = offsetChars + qMax(1, returnedChars);
        }

        cleanup();

        QJsonObject out{
            {"plot_id", reportedPlotId},
            {"title", docTitle},
            {"format", "docx"},
            {"source_extension", origExt},
            {"engine", parseEngine.isEmpty() ? QStringLiteral("cpp_docx_xml") : parseEngine},
            {"offset_chars", offsetChars},
            {"max_chars_applied", maxChars},
            {"returned_chars", returnedChars},
            {"total_chars", seenChars},
            {"paragraph_count", paragraphs.size()},
            {"table_count", tables.size()},
            {"sections_count", docModel.sectionsCount},
            {"truncated", truncated},
            {"paragraphs", paragraphs},
            {"tables", tables},
            {"ordered_blocks", orderedBlocks},
            {"headers_footers", headersFooters}
        };
        if (!footnotesJson.isEmpty()) out.insert("footnotes", footnotesJson);
        if (!endnotesJson.isEmpty()) out.insert("endnotes", endnotesJson);
        if (!commentsJson.isEmpty()) out.insert("comments", commentsJson);
        if (!docModel.trackedChanges.isEmpty()) out.insert("tracked_changes_count", docModel.trackedChanges.size());
        if (!docModel.limitations.isEmpty()) out.insert("limitations", QJsonArray::fromStringList(docModel.limitations));
        QStringList lost;
        for (const AiOoxmlRelationship &rel : docModel.packageAudit.relationshipsBySource.value(docModel.packageAudit.mainPartPath)) {
            if (rel.isExternal || rel.resolvedPartPath.isEmpty()) continue;
            const bool present = std::any_of(docModel.packageAudit.parts.constBegin(), docModel.packageAudit.parts.constEnd(),
                                             [&rel](const AiOoxmlPartInfo &p) { return p.partPath.compare(rel.resolvedPartPath, Qt::CaseInsensitive) == 0; });
            const QString text = present ? QString() : lostWordPart(rel.type, rel.resolvedPartPath);
            if (!text.isEmpty()) lost << text;
        }
        if (!lost.isEmpty()) out.insert("warnings", QJsonArray::fromStringList(lost));
        if (!docModel.unsupportedFeatures.isEmpty()) {
            out.insert("unsupported_features", QJsonArray::fromStringList(docModel.unsupportedFeatures));
        }
        if (!unsupportedParts.isEmpty()) out.insert("unsupported_parts", unsupportedParts);
        if (truncated) out.insert("next_offset", nextOffsetChars);
        return makeOk(out);
    }

    // 2. Excel (.xlsx / converted .xls)
    if (effectiveExt == "xlsx") {
        AiOoxmlArchive archive;
        QString err;
        if (!archive.open(activePath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
            cleanup();
            return makeError(err);
        }

        QStringList sharedStrings;
        if (archive.hasPart(QStringLiteral("xl/sharedStrings.xml"))) {
            QByteArray ssBytes;
            if (!archive.readPart(QStringLiteral("xl/sharedStrings.xml"), ssBytes, &err)) {
                cleanup();
                return makeError(err);
            }
            QDomDocument ssDom;
            if (!AiExcelWorkbookModel::parseSpreadsheetXml(ssBytes, ssDom, &err)) {
                cleanup();
                return makeError(QStringLiteral("Таблица текстов книги (xl/sharedStrings.xml) повреждена, содержимое не прочитано. %1").arg(err));
            }
            for (QDomElement si = ssDom.documentElement().firstChildElement("si"); !si.isNull(); si = si.nextSiblingElement("si")) {
                sharedStrings.append(AiExcelWorkbookModel::richText(si));
            }
        }
        QStringList damaged;

        QMap<QString, QString> relTargetMap;
        if (archive.hasPart(QStringLiteral("xl/_rels/workbook.xml.rels"))) {
            QByteArray relsBytes;
            if (!archive.readPart(QStringLiteral("xl/_rels/workbook.xml.rels"), relsBytes, &err)) {
                cleanup();
                return makeError(err);
            }
            QDomDocument rDom;
            if (AiOoxmlPackage::setDomContent(rDom, relsBytes)) {
                const QDomNodeList rels = rDom.elementsByTagName("Relationship");
                for (int i = 0; i < rels.count(); ++i) {
                    const QDomElement re = rels.at(i).toElement();
                    const QString id = re.attribute("Id");
                    const QString tgt = re.attribute("Target");
                    const QString resolved = AiOoxmlArchive::resolveRelativePartPath(QStringLiteral("xl"), tgt);
                    if (!id.isEmpty() && !resolved.isEmpty()) {
                        relTargetMap.insert(id, resolved);
                    }
                }
            }
        }

        // Resolve ordered (sheetName, worksheetPartPath) pairs via workbook.xml + workbook.xml.rels
        // (avoids sheet10.xml sorting before sheet2.xml when >9 sheets exist!)
        QList<QPair<QString, QString>> orderedSheets;
        bool workbookXmlParsed = false;
        if (archive.hasPart(QStringLiteral("xl/workbook.xml"))) {
            QByteArray wbBytes;
            if (!archive.readPart(QStringLiteral("xl/workbook.xml"), wbBytes, &err)) {
                cleanup();
                return makeError(err);
            }
            QDomDocument wbDom;
            if (!AiExcelWorkbookModel::parseSpreadsheetXml(wbBytes, wbDom, &err)) {
                cleanup();
                return makeError(QStringLiteral("Ошибка разбора XML в xl/workbook.xml. %1").arg(err));
            }
            workbookXmlParsed = true;
            const QDomNodeList shList = wbDom.elementsByTagName("sheet");
            for (int i = 0; i < shList.count(); ++i) {
                const QDomElement sh = shList.at(i).toElement();
                const QString nm = sh.attribute("name");
                QString rId = sh.attribute("r:id");
                if (rId.isEmpty()) rId = sh.attribute("id");
                const QString partPath = relTargetMap.value(rId);
                if (!partPath.isEmpty() && archive.hasPart(partPath)) {
                    orderedSheets.append({nm.isEmpty() ? partPath : nm, partPath});
                } else {
                    damaged << QStringLiteral("Лист «%1» не прочитан: в файле нет его данных.").arg(nm);
                }
            }
        }
        if (orderedSheets.isEmpty()) {
            damaged << (workbookXmlParsed
                ? QStringLiteral("В xl/workbook.xml нет ни одного читаемого листа, поэтому показаны найденные части без имён листов.")
                : QStringLiteral("В файле нет xl/workbook.xml: имена, порядок и скрытость листов неизвестны."));
            QStringList wsParts = archive.matchingParts(QStringLiteral("xl/worksheets/sheet"), QStringLiteral(".xml"));
            std::sort(wsParts.begin(), wsParts.end(), [](const QString &a, const QString &b) {
                static const QRegularExpression numRe(QStringLiteral(R"((\d+))"));
                const auto ma = numRe.match(a), mb = numRe.match(b);
                if (ma.hasMatch() && mb.hasMatch()) return ma.captured(1).toInt() < mb.captured(1).toInt();
                return a < b;
            });
            for (const QString &sp : wsParts) {
                const QString shortNm = sp.mid(sp.lastIndexOf(QLatin1Char('/')) + 1);
                orderedSheets.append({shortNm, sp});
            }
        }
        if (orderedSheets.isEmpty()) {
            cleanup();
            return makeError(workbookXmlParsed
                ? QStringLiteral("В файле нет ни одного читаемого листа Excel: он повреждён.")
                : QStringLiteral("В архиве отсутствует xl/workbook.xml — файл не является корректным .xlsx."));
        }

        QJsonArray sheetsOut;
        int seenChars = 0;
        int returnedChars = 0;
        int nextOffsetChars = offsetChars;
        bool truncated = false;

        for (int sIdx = 0; sIdx < orderedSheets.size(); ++sIdx) {
            if (AiToolCancellation::isCancelled()) {
                cleanup();
                return makeError(QStringLiteral("Чтение Excel остановлено пользователем."));
            }
            QByteArray wsBytes;
            if (!archive.readPart(orderedSheets[sIdx].second, wsBytes, &err)) {
                cleanup();
                return makeError(err);
            }
            QDomDocument wsDom;
            if (!AiExcelWorkbookModel::parseSpreadsheetXml(wsBytes, wsDom, &err)) {
                cleanup();
                return makeError(QStringLiteral("Лист «%1» (%2) повреждён и не прочитан. %3").arg(orderedSheets[sIdx].first, orderedSheets[sIdx].second, err));
            }
            int lostTexts = 0;

            QJsonArray rowsArr;
            const QDomNodeList rowNodes = wsDom.elementsByTagName("row");
            for (int r = 0; r < rowNodes.count(); ++r) {
                if ((r & 127) == 0 && AiToolCancellation::isCancelled()) {
                    cleanup();
                    return makeError(QStringLiteral("Чтение Excel остановлено пользователем."));
                }
                const QDomElement rowEl = rowNodes.at(r).toElement();
                QJsonArray cellsArr;
                int rowLen = 0;
                for (QDomElement c = rowEl.firstChildElement("c"); !c.isNull(); c = c.nextSiblingElement("c")) {
                    const QString ctype = c.attribute("t");
                    QString val;
                    if (ctype == "s") {
                        const QString ref = c.firstChildElement("v").text();
                        bool isNumber = false;
                        const int idx = ref.toInt(&isNumber);
                        if (isNumber && idx >= 0 && idx < sharedStrings.size()) val = sharedStrings.at(idx);
                        else if (!ref.isEmpty()) ++lostTexts;
                    } else if (ctype == "inlineStr") {
                        const QDomNodeList tNodes = c.elementsByTagName("t");
                        for (int k = 0; k < tNodes.count(); ++k) val += tNodes.at(k).toElement().text();
                    } else {
                        val = c.firstChildElement("v").text();
                    }
                    cellsArr.append(val);
                    rowLen += val.size();
                }
                const int effRowLen = qMax(1, rowLen);
                if (seenChars + effRowLen > offsetChars) {
                    if (returnedChars < maxChars) {
                        rowsArr.append(cellsArr);
                        returnedChars += effRowLen;
                        nextOffsetChars = seenChars + effRowLen;
                    } else {
                        truncated = true;
                    }
                }
                seenChars += effRowLen;
            }
            if (lostTexts > 0) {
                damaged << QStringLiteral("Лист «%1»: текст %2 ячеек не прочитан, в файле повреждена или отсутствует таблица текстов (xl/sharedStrings.xml).")
                               .arg(orderedSheets[sIdx].first).arg(lostTexts);
            }
            if (!rowsArr.isEmpty()) {
                sheetsOut.append(QJsonObject{
                    {"name", orderedSheets[sIdx].first},
                    {"row_count", rowsArr.size()},
                    {"rows", rowsArr}
                });
            }
        }

        if (truncated && nextOffsetChars <= offsetChars) {
            nextOffsetChars = offsetChars + qMax(1, returnedChars);
        }

        QJsonArray unsupportedParts;
        for (const QString &p : archive.partNames()) {
            if (p.startsWith(QStringLiteral("xl/charts/"), Qt::CaseInsensitive) &&
                !unsupportedParts.contains(QStringLiteral("xl/charts"))) {
                unsupportedParts.append(QStringLiteral("xl/charts"));
            } else if (p.startsWith(QStringLiteral("xl/pivotTables/"), Qt::CaseInsensitive) &&
                       !unsupportedParts.contains(QStringLiteral("xl/pivotTables"))) {
                unsupportedParts.append(QStringLiteral("xl/pivotTables"));
            } else if (p.startsWith(QStringLiteral("xl/externalLinks/"), Qt::CaseInsensitive) &&
                       !unsupportedParts.contains(QStringLiteral("xl/externalLinks"))) {
                unsupportedParts.append(QStringLiteral("xl/externalLinks"));
            } else if (p.compare(QStringLiteral("xl/vbaProject.bin"), Qt::CaseInsensitive) == 0 &&
                       !unsupportedParts.contains(QStringLiteral("xl/vbaProject.bin"))) {
                unsupportedParts.append(QStringLiteral("xl/vbaProject.bin"));
            } else if (p.startsWith(QStringLiteral("xl/comments"), Qt::CaseInsensitive) &&
                       !unsupportedParts.contains(QStringLiteral("xl/comments"))) {
                unsupportedParts.append(QStringLiteral("xl/comments"));
            }
        }

        cleanup();

        QJsonObject out{
            {"plot_id", reportedPlotId},
            {"title", docTitle},
            {"format", "xlsx"},
            {"source_extension", origExt},
            {"engine", parseEngine.isEmpty() ? QStringLiteral("cpp_xlsx_xml") : parseEngine},
            {"offset_chars", offsetChars},
            {"max_chars_applied", maxChars},
            {"returned_chars", returnedChars},
            {"total_chars", seenChars},
            {"sheet_count", sheetsOut.size()},
            {"truncated", truncated},
            {"sheets", sheetsOut}
        };
        if (!unsupportedParts.isEmpty()) out.insert("unsupported_parts", unsupportedParts);
        if (!damaged.isEmpty()) out.insert("warnings", QJsonArray::fromStringList(damaged));
        if (truncated) out.insert("next_offset", nextOffsetChars);
        return makeOk(out);
    }

    // 3. PDF (100% Python-free: native Qt6Pdf / PDFium text + auto scan detection -> offline Windows OCR + Vision JPEGs)
    if (effectiveExt == "pdf") {
#ifdef _DEBUG
        const QString pdfDllName = QStringLiteral("Qt6Pdfd");
#else
        const QString pdfDllName = QStringLiteral("Qt6Pdf");
#endif
        const int startPage1 = qMax(1, args.value("start_page").toInt(1));
        const int maxPagesArg = args.value("max_pages").toInt(0);
        const bool includeVisionForScans = args.value("include_vision_for_scans").toBool(true);

        const AiPdfPreflight preflight = AiPdfPreflight::check(activePath);
        if (!preflight.fatal.isEmpty()) {
            cleanup();
            return makeError(preflight.fatal);
        }

        QLibrary pdfLib(pdfDllName);
        if (pdfLib.load()) {
            QPdfDocument pdf;
            const auto status = pdf.load(activePath);
            if (status == QPdfDocument::Error::None) {
                const int totalPages = pdf.pageCount();
                QHash<int, AiPdfPageNotes> notes;
                {
                    QFile raw(activePath);
                    QList<int> wanted;
                    const int from = qBound(0, startPage1 - 1, qMax(0, totalPages - 1));
                    const int to = maxPagesArg > 0 ? qMin(totalPages, from + maxPagesArg) : totalPages;
                    for (int i = from; i < to; ++i) wanted.append(i);
                    if (raw.open(QIODevice::ReadOnly)) notes = AiPdfVectorExtractor::readPageNotes(raw.readAll(), wanted);
                }
                QStringList textLimits = preflight.warnings;
                const int startIdx = qBound(0, startPage1 - 1, qMax(0, totalPages - 1));
                const int maxScanPages = maxPagesArg > 0 ? qBound(1, maxPagesArg, 20) : 10;
                const int endIdx = (maxPagesArg > 0)
                    ? qMin(totalPages - 1, startIdx + qBound(1, maxPagesArg, 30) - 1)
                    : (totalPages - 1);

                QJsonArray pagesArr;
                QJsonArray visionImages;
                int seenChars = 0;
                int returnedChars = 0;
                int scannedPagesCount = 0;
                int ocrSucceededPages = 0;
                bool ocrChecked = false;
                bool ocrAvailable = false;
                QString ocrLanguageUsed;
                QString lastOcrError;
                bool truncated = false;
                int lastProcessedPage1 = startIdx;

                for (int i = startIdx; i <= endIdx; ++i) {
                    if (AiToolCancellation::isCancelled()) {
                        pdf.close();
                        cleanup();
                        return makeError(QStringLiteral("Чтение / OCR PDF остановлено пользователем."));
                    }
                    bool fractionsLeft = false;
                    QString txt = AiPdfDocumentReader::pageText(pdf, i, &fractionsLeft).trimmed();
                    if (fractionsLeft) {
                        textLimits.append(QStringLiteral("Страница %1: дроби, набранные в две строки, разобраны не все — размеры сверьте с изображением страницы.").arg(i + 1));
                    }
                    // PDFium marks a hyphen at the end of a line with U+FFFE: put the word together.
                    static const QRegularExpression wrapped(QStringLiteral("\\x{FFFE}\\s*"));
                    txt.replace(wrapped, QString());
                    const AiPdfPageNotes extra = notes.value(i);
                    for (const AiPdfPageNotes::Note &n : extra.notes) {
                        const bool field = n.kind == QLatin1String("form_field");
                        txt += (txt.isEmpty() ? QString() : QStringLiteral("\n")) +
                               QStringLiteral("[%1%2] %3").arg(field ? QStringLiteral("Поле") : QStringLiteral("Примечание"),
                                                               n.title.isEmpty() ? QString() : QStringLiteral(": ") + n.title, n.text);
                    }
                    if (extra.unmappedGlyphs > 0) {
                        textLimits.append(QStringLiteral("Страница %1: %2 из %3 знаков набраны шрифтом без таблицы символов — текст может не совпадать "
                                                         "с напечатанным, сверьте с изображением страницы.")
                                              .arg(i + 1).arg(extra.unmappedGlyphs).arg(extra.glyphs));
                    }
                    bool isScannedPage = countNonWhitespace(txt) < 25;
                    QString sourceKind = QStringLiteral("text_layer");

                    if (isScannedPage) {
                        if (!ocrChecked) {
                            ocrChecked = true;
                            ocrAvailable = AiWindowsOcr::isAvailable();
                            if (!ocrAvailable) {
                                lastOcrError = QStringLiteral("На этом ПК не установлены языковые пакеты Windows OCR (при наличии Vision у выбранной модели скан передаётся как изображение; в текстовом режиме распознать растровый скан невозможно).");
                            }
                        }
                        const int effectiveMaxScanPages = ocrAvailable ? maxScanPages : qMin(maxScanPages, 5);
                        if (scannedPagesCount >= effectiveMaxScanPages) {
                            truncated = true;
                            break;
                        }
                        scannedPagesCount++;
                        sourceKind = ocrAvailable ? QStringLiteral("scan_ocr") : QStringLiteral("scan_vision");

                        const int renderPx = ocrAvailable ? 2200 : 1440;
                        const QImage pageImg = renderPdfPageImage(pdf, i, renderPx);
                        if (!pageImg.isNull()) {
                            if (ocrAvailable) {
                                QString ocrText;
                                QString lang;
                                QString err;
                                if (AiWindowsOcr::recognizeImage(pageImg, ocrText, &lang, &err)) {
                                    if (!lang.isEmpty()) ocrLanguageUsed = lang;
                                    if (!ocrText.trimmed().isEmpty()) {
                                        // The text, notes and form fields of the file are exact, a recognised text is a guess.
                                        txt = txt.isEmpty() ? ocrText.trimmed()
                                                            : txt + QStringLiteral("\n[Распознано по изображению страницы] ") + ocrText.trimmed();
                                        ocrSucceededPages++;
                                    }
                                } else if (!err.isEmpty()) {
                                    lastOcrError = err;
                                }
                            }

                            // Attach compressed Vision JPEGs: up to 5 when OCR isn't installed, up to 3 alongside OCR
                            const int maxVision = ocrAvailable ? 3 : 5;
                            if (includeVisionForScans && visionImages.size() < maxVision) {
                                const QString dataUrl = encodeImageToJpegDataUrl(pageImg, 1440, 80);
                                if (!dataUrl.isEmpty()) {
                                    visionImages.append(QJsonObject{
                                        {"label", QStringLiteral("PDF «%1» — стр. %2/%3").arg(docTitle).arg(i + 1).arg(totalPages)},
                                        {"mime", QStringLiteral("image/jpeg")},
                                        {"data_url", dataUrl}
                                    });
                                }
                            }
                        }
                    }

                    const int pageLen = txt.size();
                    if (isScannedPage || seenChars + pageLen > offsetChars) {
                        if (returnedChars < maxChars) {
                            const int skip = isScannedPage ? 0 : qMax(0, offsetChars - seenChars);
                            const QString part = txt.mid(skip, maxChars - returnedChars);
                            QJsonObject pObj{
                                {"page", i + 1},
                                {"source", sourceKind},
                                {"text", part}
                            };
                            pagesArr.append(pObj);
                            returnedChars += qMax(1, part.size());
                            if (!isScannedPage && skip + part.size() < pageLen) {
                                truncated = true;
                                lastProcessedPage1 = i + 1;
                                break;
                            }
                        } else {
                            truncated = true;
                            break;
                        }
                    }
                    seenChars += pageLen;
                    lastProcessedPage1 = i + 1;
                }

                if (lastProcessedPage1 < totalPages) {
                    truncated = true;
                }

                pdf.close();
                cleanup();

                const bool isScannedDoc = scannedPagesCount > 0;
                QJsonObject out{
                    {"plot_id", reportedPlotId},
                    {"title", docTitle},
                    {"format", "pdf"},
                    {"engine", isScannedDoc ? QStringLiteral("qt6pdf+windows_ocr+vision") : QStringLiteral("qt6pdf_native")},
                    {"is_scanned", isScannedDoc},
                    {"total_pages", totalPages},
                    {"start_page", startIdx + 1},
                    {"extracted_pages", pagesArr.size()},
                    {"scanned_pages_processed", scannedPagesCount},
                    {"offset_chars", offsetChars},
                    {"returned_chars", returnedChars},
                    {"total_chars", seenChars},
                    {"truncated", truncated},
                    {"pages", pagesArr}
                };
                if (!textLimits.isEmpty()) out.insert("limitations", QJsonArray::fromStringList(textLimits));
                if (!ocrLanguageUsed.isEmpty()) out.insert("ocr_language", ocrLanguageUsed);
                if (!lastOcrError.isEmpty()) out.insert("ocr_warning", lastOcrError);
                if (isScannedDoc) {
                    out.insert("vision_pages_attached", visionImages.size());
                    out.insert("hint", QStringLiteral(
                        "Документ содержит отсканированные страницы. Выполнен локальный Windows OCR (%1/%2 стр.)%3. "
                        "Для визуального просмотра конкретных страниц (печати, подписи, таблицы, штампы) можно вызвать inspect_document_images(plot_id, start_page, max_pages).")
                                           .arg(ocrSucceededPages)
                                           .arg(scannedPagesCount)
                                           .arg(visionImages.isEmpty()
                                                    ? QString()
                                                    : QStringLiteral(" и приложено %1 изображений страниц для Vision-анализа").arg(visionImages.size())));
                }
                if (truncated) {
                    if (lastProcessedPage1 < totalPages) {
                        out.insert("next_page", lastProcessedPage1 + 1);
                    } else {
                        out.insert("next_offset", offsetChars + returnedChars);
                    }
                }
                if (!visionImages.isEmpty()) {
                    out.insert("_vision_images", visionImages);
                }
                return makeOk(out);
            }
            cleanup();
            if (status == QPdfDocument::Error::IncorrectPassword || status == QPdfDocument::Error::UnsupportedSecurityScheme) {
                return makeError(QStringLiteral("PDF защищён паролем: текст не прочитан. Снимите защиту и повторите."));
            }
            return makeError(QStringLiteral("PDF не открывается: файл повреждён или это не PDF. Текст не прочитан."));
        }

        // Pure C++ fallback (when Qt6Pdf.dll is not deployed): decompress FlateDecode streams via Qt's built-in qUncompress
        QFile pf(activePath);
        if (!pf.open(QIODevice::ReadOnly)) {
            cleanup();
            return makeError("Не удалось открыть PDF-документ.");
        }
        const QByteArray raw = pf.readAll();
        pf.close();

        const int pageCount = raw.count("/Type /Page") + raw.count("/Type/Page");
        QString extracted;
        int pos = 0;
        while ((pos = raw.indexOf("stream", pos)) != -1 && extracted.size() < offsetChars + maxChars) {
            int start = pos + 6;
            if (start < raw.size() && raw[start] == '\r') start++;
            if (start < raw.size() && raw[start] == '\n') start++;
            int end = raw.indexOf("endstream", start);
            if (end == -1) break;

            QByteArray chunk = raw.mid(start, end - start);
            QByteArray header(4, '\0');
            const quint32 expected = static_cast<quint32>(qMin<qsizetype>(chunk.size() * 12 + 4096, 4 * 1024 * 1024));
            header[0] = static_cast<char>((expected >> 24) & 0xFF);
            header[1] = static_cast<char>((expected >> 16) & 0xFF);
            header[2] = static_cast<char>((expected >> 8) & 0xFF);
            header[3] = static_cast<char>(expected & 0xFF);
            QByteArray inflated = qUncompress(header + chunk);
            const QByteArray &streamData = inflated.isEmpty() ? chunk : inflated;

            static const QRegularExpression litRe(R"(\(([^()\\]{2,200})\)\s*Tj)");
            auto it = litRe.globalMatch(QString::fromLatin1(streamData));
            while (it.hasNext() && extracted.size() < offsetChars + maxChars) {
                extracted += it.next().captured(1) + " ";
            }
            pos = end + 9;
        }

        cleanup();
        const QString trimmed = extracted.trimmed();
        const QString slice = trimmed.mid(offsetChars, maxChars);
        return makeOk(QJsonObject{
            {"plot_id", reportedPlotId},
            {"title", docTitle},
            {"format", "pdf"},
            {"engine", "cpp_builtin"},
            {"total_pages", pageCount},
            {"offset_chars", offsetChars},
            {"returned_chars", slice.size()},
            {"text_preview", slice},
            {"note", QStringLiteral("Для чтения PDF-сканов (Windows OCR + Vision) положите Qt6Pdf.dll рядом с %1 — Python не требуется.")
                         .arg(AiHostRegistry::identity().hostExecutableName)}
        });
    }

    // 3b. Raster images / scans (.png, .jpg, .jpeg, .bmp, .tif, .tiff, .webp)
    if (isRasterImageExt(effectiveExt)) {
        QJsonObject imgArgs = args;
        if (plotId <= 0) imgArgs.insert("file_path", activePath);
        cleanup();
        return inspectDocumentImages(imgArgs);
    }

    // 4. DWG
    if (effectiveExt == "dwg") {
        QJsonObject specArgs{{"dwg_path", activePath}};
        QJsonObject res = extractDwgSpecData(specArgs);
        cleanup();
        return res;
    }

    // 5. Plain text fallback (STRICT whitelist + binary guard — NEVER dump raw binary bytes into LLM!)
    static const QSet<QString> kPlainTextExts{
        "txt", "csv", "tsv", "json", "xml", "md", "log", "ini", "cfg",
        "lsp", "scr", "sql", "html", "htm", "yaml", "yml", "dxf", "bat", "ps1",
        "ifc", "step", "stp", "iges", "igs", "obj", "stl", "py", "scad"
    };
    if (!kPlainTextExts.contains(effectiveExt)) {
        cleanup();
        return makeError(QString("Формат .%1 является бинарным или не поддерживается для извлечения текста. "
                                 "Поддерживаются: .docx, .doc, .rtf, .xlsx, .xls, .pdf (включая сканы), .png/.jpg/.tif, .dwg, .ifc/.step/.obj и текстовые файлы.")
                             .arg(origExt));
    }

    QFile tf(activePath);
    if (!tf.open(QIODevice::ReadOnly)) {
        cleanup();
        return makeError(QString("Не удалось открыть текстовый файл .%1.").arg(origExt));
    }
    const QByteArray rawBytes = tf.readAll();
    tf.close();
    cleanup();

    const bool utf16 = rawBytes.startsWith("\xFF\xFE") || rawBytes.startsWith("\xFE\xFF");
    if (!utf16 && looksLikeBinaryData(rawBytes)) {
        return makeError(QString("Файл .%1 содержит бинарные данные и не может быть прочитан как текст.").arg(origExt));
    }

    // Auto-detect UTF-8 vs Windows-1251 (CP1251 is very common for Russian .csv, .lsp, .scr, .bat files)
    QString text;
    if (utf16) {
        QStringDecoder decoder(QStringDecoder::Utf16); // the byte order mark gives the order
        text = decoder.decode(rawBytes);
    } else if (rawBytes.startsWith("\xEF\xBB\xBF")) {
        text = QString::fromUtf8(rawBytes.mid(3));
    } else {
        const QString utf8Candidate = QString::fromUtf8(rawBytes);
#ifdef Q_OS_WIN
        // If UTF-8 decoding produced replacement chars U+FFFD, decode as Windows-1251
        if (utf8Candidate.contains(QChar(0xFFFD))) {
            const int wLen = MultiByteToWideChar(1251, 0, rawBytes.constData(), static_cast<int>(rawBytes.size()), nullptr, 0);
            if (wLen > 0) {
                QString wStr(wLen, Qt::Uninitialized);
                MultiByteToWideChar(1251, 0, rawBytes.constData(), static_cast<int>(rawBytes.size()),
                                    reinterpret_cast<LPWSTR>(wStr.data()), wLen);
                text = wStr;
            } else {
                text = utf8Candidate;
            }
        } else {
            text = utf8Candidate;
        }
#else
        text = utf8Candidate;
#endif
    }
    const QString slice = text.mid(offsetChars, maxChars);
    const bool truncated = (offsetChars + slice.size()) < text.size();
    QJsonObject out{
        {"plot_id", reportedPlotId},
        {"title", docTitle},
        {"format", origExt},
        {"offset_chars", offsetChars},
        {"returned_chars", slice.size()},
        {"total_chars", text.size()},
        {"truncated", truncated},
        {"text", slice}
    };
    static const QSet<QString> kStepText{"ifc", "step", "stp"};
    if (rawBytes.isEmpty()) return makeError(QStringLiteral("Файл «%1» пуст (0 байт).").arg(docTitle));
    if (kStepText.contains(effectiveExt) && !rawBytes.right(4096).contains("END-ISO-10303-21")) {
        out.insert("warnings", QJsonArray{QStringLiteral("Файл обрывается: в конце нет отметки END-ISO-10303-21, часть модели отсутствует.")});
    }
    if (truncated) out.insert("next_offset", offsetChars + slice.size());
    return makeOk(out);
}

QJsonObject AiCadOfficeEngine::inspectDocumentImages(const QJsonObject &args)
{
    const int origPlotId = args.value("_orig_plot_id").toInt(0);
    const int plotId = args.value("plot_id").toInt(0);
    const int reportedPlotId = (plotId > 0) ? plotId : origPlotId;
    QString filePath = args.value("file_path").toString().trimmed();
    const int startPage1 = qMax(1, args.value("start_page").toInt(1));
    const int maxPages = qBound(1, args.value("max_pages").toInt(4), 6);
    const int maxPx = qBound(800, args.value("max_px").toInt(1536), 2048);
    const bool runOcr = args.value("run_ocr").toBool(true);

    bool cleanupFile = false;
    QString ext;
    QString docTitle = args.value("_plot_title").toString().trimmed();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    if (plotId > 0) {
        auto *host = AiHostRegistry::host();
        AiHostDocumentInfo docInfo;
        if (!host->getDocumentInfo(plotId, docInfo)) {
            return makeError(QString("Документ #%1 не найден.").arg(plotId));
        }
        ext = docInfo.extension.trimmed().toLower();
        while (ext.startsWith('.')) ext.remove(0, 1);
        if (ext == QStringLiteral("dwg") || ext == QStringLiteral("dxf")) {
            return AiDwgEngine::renderDwgPreview(args);
        }
        docTitle = docInfo.displayTitle.trimmed();
        if (docTitle.isEmpty()) {
            const QString nTop = docInfo.nameTop.trimmed();
            const QString nBot = docInfo.name.trimmed();
            if (!nTop.isEmpty() && !nBot.isEmpty() && nTop.compare(nBot, Qt::CaseInsensitive) != 0) {
                docTitle = nTop + QStringLiteral(" / ") + nBot;
            } else {
                docTitle = !nBot.isEmpty() ? nBot : nTop;
            }
        }
        if (ext.isEmpty()) ext = "bin";
        filePath = defaultTempDir() + QString("vis_%1_%2.%3").arg(uid).arg(plotId).arg(ext);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, filePath, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QString("Не удалось скачать файл документа #%1 из хранилища.").arg(plotId) : dlErr);
        }
        cleanupFile = true;
    } else {
        if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
            return makeError(QString("Файл не найден: %1").arg(filePath));
        }
        ext = QFileInfo(filePath).suffix().toLower();
        if (ext == QStringLiteral("dwg") || ext == QStringLiteral("dxf")) {
            return AiDwgEngine::renderDwgPreview(args);
        }
        if (docTitle.isEmpty()) docTitle = QFileInfo(filePath).fileName();
    }

    auto cleanup = [&]() {
        if (cleanupFile && !filePath.isEmpty()) QFile::remove(filePath);
    };

    QJsonArray pagesMeta;
    QJsonArray visionImages;
    QString ocrLangUsed;
    QString ocrErrLast;
    int totalPages = 0;

    if (ext == "pdf") {
#ifdef _DEBUG
        const QString pdfDllName = QStringLiteral("Qt6Pdfd");
#else
        const QString pdfDllName = QStringLiteral("Qt6Pdf");
#endif
        QLibrary pdfLib(pdfDllName);
        if (!pdfLib.load()) {
            cleanup();
            return makeError(QString("Не удалось загрузить %1.dll для рендера страниц PDF.").arg(pdfDllName));
        }

        const AiPdfPreflight preflight = AiPdfPreflight::check(filePath);
        if (!preflight.fatal.isEmpty()) {
            cleanup();
            return makeError(preflight.fatal);
        }
        QPdfDocument pdf;
        const auto pdfStatus = pdf.load(filePath);
        if (pdfStatus != QPdfDocument::Error::None) {
            cleanup();
            return makeError(pdfStatus == QPdfDocument::Error::IncorrectPassword || pdfStatus == QPdfDocument::Error::UnsupportedSecurityScheme
                ? QStringLiteral("PDF защищён паролем: страницы не показаны. Снимите защиту и повторите.")
                : QStringLiteral("PDF не открывается: файл повреждён или это не PDF. Страницы не показаны."));
        }

        totalPages = pdf.pageCount();
        const int startIdx = qBound(0, startPage1 - 1, qMax(0, totalPages - 1));
        const int endIdx = qMin(totalPages - 1, startIdx + maxPages - 1);
        QStringList unreadPages;

        for (int i = startIdx; i <= endIdx; ++i) {
            if (AiToolCancellation::isCancelled()) {
                pdf.close();
                cleanup();
                return makeError(QStringLiteral("Рендер / OCR страниц PDF остановлен пользователем."));
            }
            const QImage img = renderPdfPageImage(pdf, i, qMax(maxPx, runOcr ? 1900 : maxPx));
            if (img.isNull()) {
                unreadPages << QString::number(i + 1);
                continue;
            }

            const QString dataUrl = encodeImageToJpegDataUrl(img, maxPx, 82);
            if (!dataUrl.isEmpty()) {
                visionImages.append(QJsonObject{
                    {"label", QStringLiteral("PDF «%1» — стр. %2/%3").arg(docTitle).arg(i + 1).arg(totalPages)},
                    {"mime", QStringLiteral("image/jpeg")},
                    {"data_url", dataUrl}
                });
            }

            QJsonObject pm{
                {"page", i + 1},
                {"width", img.width()},
                {"height", img.height()},
                {"image_attached", !dataUrl.isEmpty()}
            };
            if (runOcr) {
                QString txt = pdf.getAllText(i).text().trimmed();
                if (countNonWhitespace(txt) >= 25) {
                    pm.insert("source", QStringLiteral("text_layer"));
                    pm.insert("text", txt.left(6000));
                } else {
                    QString ocrTxt, lang, err;
                    if (AiWindowsOcr::recognizeImage(img, ocrTxt, &lang, &err)) {
                        if (!lang.isEmpty()) ocrLangUsed = lang;
                        pm.insert("source", QStringLiteral("windows_ocr"));
                        if (!txt.isEmpty()) pm.insert("text", txt); // exact, unlike the recognised text
                        pm.insert("ocr_text", ocrTxt.left(6000));
                    } else if (!err.isEmpty()) {
                        ocrErrLast = err;
                        pm.insert("ocr_error", err);
                    }
                }
            }
            pagesMeta.append(pm);
        }
        pdf.close();
        cleanup();

        const bool hasMore = (endIdx + 1) < totalPages;
        QJsonObject out{
            {"plot_id", reportedPlotId},
            {"title", docTitle},
            {"format", "pdf"},
            {"total_pages", totalPages},
            {"start_page", startIdx + 1},
            {"rendered_pages", pagesMeta.size()},
            {"has_more_pages", hasMore},
            {"pages", pagesMeta}
        };
        if (hasMore) out.insert("next_page", endIdx + 2);
        QStringList damaged = preflight.warnings;
        if (!unreadPages.isEmpty()) damaged << QStringLiteral("Страницы PDF повреждены и не показаны: %1.").arg(unreadPages.join(QStringLiteral(", ")));
        if (!damaged.isEmpty()) out.insert("warnings", QJsonArray::fromStringList(damaged));
        if (!ocrLangUsed.isEmpty()) out.insert("ocr_language", ocrLangUsed);
        if (!ocrErrLast.isEmpty()) out.insert("ocr_warning", ocrErrLast);
        if (!visionImages.isEmpty()) out.insert("_vision_images", visionImages);
        return makeOk(out);
    }

    if (isRasterImageExt(ext)) {
        QImageReader reader(filePath);
        reader.setAutoTransform(true);
        QString readerErr;
        if (!AiRasterToCadVectorizer::prepareSheetReader(reader, &readerErr)) {
            cleanup();
            return makeError(readerErr);
        }
        const QString cutOff = pictureCutOffWarning(filePath);
        const int imgCount = qMax(1, reader.imageCount());
        totalPages = imgCount;
        const int startIdx = qBound(0, startPage1 - 1, imgCount - 1);
        const int endIdx = qMin(imgCount - 1, startIdx + maxPages - 1);

        for (int i = 0; i <= endIdx; ++i) {
            if (AiToolCancellation::isCancelled()) {
                cleanup();
                return makeError(QStringLiteral("Распознавание изображений остановлено пользователем."));
            }
            if (i > 0 && !reader.jumpToNextImage()) break;
            if (i < startIdx) continue;
            const QImage img = reader.read();
            if (img.isNull()) continue;

            const QString dataUrl = encodeImageToJpegDataUrl(img, maxPx, 82);
            if (!dataUrl.isEmpty()) {
                visionImages.append(QJsonObject{
                    {"label", imgCount > 1
                                  ? QStringLiteral("Изображение «%1» — стр. %2/%3").arg(docTitle).arg(i + 1).arg(imgCount)
                                  : QStringLiteral("Изображение «%1»").arg(docTitle)},
                    {"mime", QStringLiteral("image/jpeg")},
                    {"data_url", dataUrl}
                });
            }

            QJsonObject pm{
                {"page", i + 1},
                {"width", img.width()},
                {"height", img.height()},
                {"image_attached", !dataUrl.isEmpty()}
            };
            if (runOcr) {
                QString ocrTxt, lang, err;
                if (AiWindowsOcr::recognizeImage(img, ocrTxt, &lang, &err)) {
                    if (!lang.isEmpty()) ocrLangUsed = lang;
                    pm.insert("ocr_text", ocrTxt.left(12000));
                } else if (!err.isEmpty()) {
                    ocrErrLast = err;
                    pm.insert("ocr_error", err);
                }
            }
            pagesMeta.append(pm);
        }
        cleanup();

        if (pagesMeta.isEmpty()) {
            return makeError(QString("Не удалось декодировать изображение .%1.").arg(ext));
        }

        const bool hasMore = (endIdx + 1) < totalPages;
        QJsonObject out{
            {"plot_id", reportedPlotId},
            {"title", docTitle},
            {"format", ext},
            {"total_pages", totalPages},
            {"start_page", startIdx + 1},
            {"rendered_pages", pagesMeta.size()},
            {"has_more_pages", hasMore},
            {"pages", pagesMeta}
        };
        if (hasMore) out.insert("next_page", endIdx + 2);
        if (!cutOff.isEmpty()) out.insert("warnings", QJsonArray{cutOff});
        if (!ocrLangUsed.isEmpty()) out.insert("ocr_language", ocrLangUsed);
        if (!ocrErrLast.isEmpty()) out.insert("ocr_warning", ocrErrLast);
        if (!visionImages.isEmpty()) out.insert("_vision_images", visionImages);
        return makeOk(out);
    }

    if (ext == QStringLiteral("dwg") || ext == QStringLiteral("dxf")) {
        cleanup();
        return AiDwgEngine::renderDwgPreview(args);
    }

    cleanup();
    return makeError(QString("inspect_document_images поддерживает PDF, DWG/DXF и изображения (.png, .jpg, .tif, .bmp), получено: .%1").arg(ext));
}

namespace WordOoxml {

static QString xmlEsc(const QString &s)
{
    QString out;
    out.reserve(s.size() + 16);
    for (const QChar ch : s) {
        const ushort u = ch.unicode();
        if (u < 0x20 && u != '\t' && u != '\n' && u != '\r') continue;
        switch (u) {
        case '&':  out += QStringLiteral("&amp;"); break;
        case '<':  out += QStringLiteral("&lt;"); break;
        case '>':  out += QStringLiteral("&gt;"); break;
        case '"':  out += QStringLiteral("&quot;"); break;
        case '\'': out += QStringLiteral("&apos;"); break;
        default:   out += ch; break;
        }
    }
    return out;
}

static QString sanitizeDocText(const QString &raw)
{
    QString s = raw;
    if (s.contains(QChar('\r'))) {
        s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        s.replace(QChar('\r'), QChar('\n'));
    }
    // Unescape stray LLM double-escaped quotes (e.g. 'АО \"Дороги и Мосты\"' -> 'АО "Дороги и Мосты"')
    if (s.contains(QStringLiteral("\\\""))) {
        s.replace(QStringLiteral("\\\""), QStringLiteral("\""));
    }
    return s;
}

static QString normalizeHexColor(QString s, bool treatWhiteAsEmpty = false)
{
    s = s.trimmed();
    if (s.startsWith(QChar('#'))) s.remove(0, 1);
    const QString low = s.toLower();
    if (low.isEmpty() || low == QStringLiteral("none") || low == QStringLiteral("transparent") ||
        (treatWhiteAsEmpty && (low == QStringLiteral("white") || low == QStringLiteral("ffffff") ||
                               low == QStringLiteral("fff") || low == QStringLiteral("белый")))) {
        return QString();
    }
    if (low == QStringLiteral("auto")) return QStringLiteral("auto");

    static const QHash<QString, QString> kNamedColors = {
        {QStringLiteral("black"), QStringLiteral("000000")},
        {QStringLiteral("черный"), QStringLiteral("000000")},
        {QStringLiteral("чёрный"), QStringLiteral("000000")},
        {QStringLiteral("white"), QStringLiteral("FFFFFF")},
        {QStringLiteral("белый"), QStringLiteral("FFFFFF")},
        {QStringLiteral("red"), QStringLiteral("FF0000")},
        {QStringLiteral("красный"), QStringLiteral("FF0000")},
        {QStringLiteral("darkred"), QStringLiteral("C00000")},
        {QStringLiteral("dark_red"), QStringLiteral("C00000")},
        {QStringLiteral("dark-red"), QStringLiteral("C00000")},
        {QStringLiteral("темно-красный"), QStringLiteral("C00000")},
        {QStringLiteral("тёмно-красный"), QStringLiteral("C00000")},
        {QStringLiteral("green"), QStringLiteral("008000")},
        {QStringLiteral("зеленый"), QStringLiteral("008000")},
        {QStringLiteral("зелёный"), QStringLiteral("008000")},
        {QStringLiteral("darkgreen"), QStringLiteral("006400")},
        {QStringLiteral("dark_green"), QStringLiteral("006400")},
        {QStringLiteral("dark-green"), QStringLiteral("006400")},
        {QStringLiteral("темно-зеленый"), QStringLiteral("006400")},
        {QStringLiteral("тёмно-зелёный"), QStringLiteral("006400")},
        {QStringLiteral("blue"), QStringLiteral("0000FF")},
        {QStringLiteral("синий"), QStringLiteral("0000FF")},
        {QStringLiteral("darkblue"), QStringLiteral("1F4E79")},
        {QStringLiteral("dark_blue"), QStringLiteral("1F4E79")},
        {QStringLiteral("dark-blue"), QStringLiteral("1F4E79")},
        {QStringLiteral("navy"), QStringLiteral("1F4E79")},
        {QStringLiteral("темно-синий"), QStringLiteral("1F4E79")},
        {QStringLiteral("тёмно-синий"), QStringLiteral("1F4E79")},
        {QStringLiteral("cyan"), QStringLiteral("00B0F0")},
        {QStringLiteral("aqua"), QStringLiteral("00B0F0")},
        {QStringLiteral("голубой"), QStringLiteral("00B0F0")},
        {QStringLiteral("yellow"), QStringLiteral("FFFF00")},
        {QStringLiteral("желтый"), QStringLiteral("FFFF00")},
        {QStringLiteral("жёлтый"), QStringLiteral("FFFF00")},
        {QStringLiteral("orange"), QStringLiteral("ED7D31")},
        {QStringLiteral("оранжевый"), QStringLiteral("ED7D31")},
        {QStringLiteral("purple"), QStringLiteral("7030A0")},
        {QStringLiteral("violet"), QStringLiteral("7030A0")},
        {QStringLiteral("фиолетовый"), QStringLiteral("7030A0")},
        {QStringLiteral("magenta"), QStringLiteral("FF00FF")},
        {QStringLiteral("pink"), QStringLiteral("FF00FF")},
        {QStringLiteral("розовый"), QStringLiteral("FF00FF")},
        {QStringLiteral("пурпурный"), QStringLiteral("FF00FF")},
        {QStringLiteral("gray"), QStringLiteral("808080")},
        {QStringLiteral("grey"), QStringLiteral("808080")},
        {QStringLiteral("серый"), QStringLiteral("808080")},
        {QStringLiteral("lightgray"), QStringLiteral("D9D9D9")},
        {QStringLiteral("lightgrey"), QStringLiteral("D9D9D9")},
        {QStringLiteral("light_gray"), QStringLiteral("D9D9D9")},
        {QStringLiteral("light-gray"), QStringLiteral("D9D9D9")},
        {QStringLiteral("светло-серый"), QStringLiteral("D9D9D9")},
        {QStringLiteral("darkgray"), QStringLiteral("595959")},
        {QStringLiteral("darkgrey"), QStringLiteral("595959")},
        {QStringLiteral("dark_gray"), QStringLiteral("595959")},
        {QStringLiteral("dark-gray"), QStringLiteral("595959")},
        {QStringLiteral("темно-серый"), QStringLiteral("595959")},
        {QStringLiteral("тёмно-серый"), QStringLiteral("595959")}
    };
    const auto nit = kNamedColors.constFind(low);
    if (nit != kNamedColors.constEnd()) return nit.value();

    static const QRegularExpression hex3Re(QStringLiteral("^[0-9A-Fa-f]{3}$"));
    if (hex3Re.match(s).hasMatch()) {
        return QStringLiteral("%1%1%2%2%3%3").arg(s[0]).arg(s[1]).arg(s[2]).toUpper();
    }
    static const QRegularExpression hex6Re(QStringLiteral("^[0-9A-Fa-f]{6}$"));
    return hex6Re.match(s).hasMatch() ? s.toUpper() : QString();
}

static QString normalizeHighlightColor(const QString &raw, QString &fallbackShadingHexOut)
{
    fallbackShadingHexOut.clear();
    const QString s = raw.trimmed();
    const QString low = s.toLower();
    if (low.isEmpty()) return QString();

    static const QHash<QString, QString> kHighlightMap = {
        {QStringLiteral("yellow"), QStringLiteral("yellow")},
        {QStringLiteral("желтый"), QStringLiteral("yellow")},
        {QStringLiteral("жёлтый"), QStringLiteral("yellow")},
        {QStringLiteral("green"), QStringLiteral("green")},
        {QStringLiteral("зеленый"), QStringLiteral("green")},
        {QStringLiteral("зелёный"), QStringLiteral("green")},
        {QStringLiteral("cyan"), QStringLiteral("cyan")},
        {QStringLiteral("aqua"), QStringLiteral("cyan")},
        {QStringLiteral("голубой"), QStringLiteral("cyan")},
        {QStringLiteral("бирюзовый"), QStringLiteral("cyan")},
        {QStringLiteral("magenta"), QStringLiteral("magenta")},
        {QStringLiteral("pink"), QStringLiteral("magenta")},
        {QStringLiteral("розовый"), QStringLiteral("magenta")},
        {QStringLiteral("пурпурный"), QStringLiteral("magenta")},
        {QStringLiteral("blue"), QStringLiteral("blue")},
        {QStringLiteral("синий"), QStringLiteral("blue")},
        {QStringLiteral("red"), QStringLiteral("red")},
        {QStringLiteral("красный"), QStringLiteral("red")},
        {QStringLiteral("darkblue"), QStringLiteral("darkBlue")},
        {QStringLiteral("dark_blue"), QStringLiteral("darkBlue")},
        {QStringLiteral("dark-blue"), QStringLiteral("darkBlue")},
        {QStringLiteral("navy"), QStringLiteral("darkBlue")},
        {QStringLiteral("темно-синий"), QStringLiteral("darkBlue")},
        {QStringLiteral("тёмно-синий"), QStringLiteral("darkBlue")},
        {QStringLiteral("darkcyan"), QStringLiteral("darkCyan")},
        {QStringLiteral("dark_cyan"), QStringLiteral("darkCyan")},
        {QStringLiteral("dark-cyan"), QStringLiteral("darkCyan")},
        {QStringLiteral("teal"), QStringLiteral("darkCyan")},
        {QStringLiteral("darkgreen"), QStringLiteral("darkGreen")},
        {QStringLiteral("dark_green"), QStringLiteral("darkGreen")},
        {QStringLiteral("dark-green"), QStringLiteral("darkGreen")},
        {QStringLiteral("темно-зеленый"), QStringLiteral("darkGreen")},
        {QStringLiteral("тёмно-зелёный"), QStringLiteral("darkGreen")},
        {QStringLiteral("darkmagenta"), QStringLiteral("darkMagenta")},
        {QStringLiteral("dark_magenta"), QStringLiteral("darkMagenta")},
        {QStringLiteral("dark-magenta"), QStringLiteral("darkMagenta")},
        {QStringLiteral("purple"), QStringLiteral("darkMagenta")},
        {QStringLiteral("фиолетовый"), QStringLiteral("darkMagenta")},
        {QStringLiteral("darkred"), QStringLiteral("darkRed")},
        {QStringLiteral("dark_red"), QStringLiteral("darkRed")},
        {QStringLiteral("dark-red"), QStringLiteral("darkRed")},
        {QStringLiteral("темно-красный"), QStringLiteral("darkRed")},
        {QStringLiteral("тёмно-красный"), QStringLiteral("darkRed")},
        {QStringLiteral("darkyellow"), QStringLiteral("darkYellow")},
        {QStringLiteral("dark_yellow"), QStringLiteral("darkYellow")},
        {QStringLiteral("dark-yellow"), QStringLiteral("darkYellow")},
        {QStringLiteral("darkgray"), QStringLiteral("darkGray")},
        {QStringLiteral("darkgrey"), QStringLiteral("darkGray")},
        {QStringLiteral("dark_gray"), QStringLiteral("darkGray")},
        {QStringLiteral("dark-gray"), QStringLiteral("darkGray")},
        {QStringLiteral("темно-серый"), QStringLiteral("darkGray")},
        {QStringLiteral("тёмно-серый"), QStringLiteral("darkGray")},
        {QStringLiteral("lightgray"), QStringLiteral("lightGray")},
        {QStringLiteral("lightgrey"), QStringLiteral("lightGray")},
        {QStringLiteral("light_gray"), QStringLiteral("lightGray")},
        {QStringLiteral("light-gray"), QStringLiteral("lightGray")},
        {QStringLiteral("gray"), QStringLiteral("lightGray")},
        {QStringLiteral("grey"), QStringLiteral("lightGray")},
        {QStringLiteral("серый"), QStringLiteral("lightGray")},
        {QStringLiteral("светло-серый"), QStringLiteral("lightGray")},
        {QStringLiteral("black"), QStringLiteral("black")},
        {QStringLiteral("черный"), QStringLiteral("black")},
        {QStringLiteral("чёрный"), QStringLiteral("black")},
        {QStringLiteral("white"), QStringLiteral("white")},
        {QStringLiteral("белый"), QStringLiteral("white")},
        {QStringLiteral("none"), QStringLiteral("none")},
        {QStringLiteral("transparent"), QStringLiteral("none")},
        {QStringLiteral("нет"), QStringLiteral("none")},
        {QStringLiteral("снять"), QStringLiteral("none")}
    };
    const auto hit = kHighlightMap.constFind(low);
    if (hit != kHighlightMap.constEnd()) return hit.value();

    // Arbitrary hex or named color (e.g. #FFE699, orange) -> fallback to <w:shd> shading
    const QString hex = normalizeHexColor(s, false);
    if (!hex.isEmpty() && hex != QStringLiteral("auto")) {
        fallbackShadingHexOut = hex;
    }
    return QString();
}

static QString normalizeUnderlineVal(const QJsonValue &v)
{
    if (v.isBool()) return v.toBool() ? QStringLiteral("single") : QStringLiteral("none");
    const QString s = v.toString().trimmed().toLower();
    if (s.isEmpty()) return QString();
    if (s == QStringLiteral("true") || s == QStringLiteral("1") || s == QStringLiteral("yes") ||
        s == QStringLiteral("single") || s == QStringLiteral("underline")) {
        return QStringLiteral("single");
    }
    if (s == QStringLiteral("false") || s == QStringLiteral("0") || s == QStringLiteral("no") ||
        s == QStringLiteral("none")) {
        return QStringLiteral("none");
    }
    if (s == QStringLiteral("double") || s == QStringLiteral("dotted") || s == QStringLiteral("dash") ||
        s == QStringLiteral("dashed") || s == QStringLiteral("wave") || s == QStringLiteral("thick") ||
        s == QStringLiteral("words")) {
        return (s == QStringLiteral("dashed")) ? QStringLiteral("dash") : s;
    }
    return QString();
}

static QString normalizeBorderStyle(const QString &raw, const QString &fallback = QStringLiteral("single"))
{
    const QString s = raw.trimmed().toLower();
    if (s == QStringLiteral("none") || s == QStringLiteral("nil")) return QStringLiteral("none");
    if (s == QStringLiteral("single") || s == QStringLiteral("solid")) return QStringLiteral("single");
    if (s == QStringLiteral("double")) return QStringLiteral("double");
    if (s == QStringLiteral("dashed") || s == QStringLiteral("dash")) return QStringLiteral("dashed");
    if (s == QStringLiteral("dotted") || s == QStringLiteral("dot")) return QStringLiteral("dotted");
    if (s == QStringLiteral("thick")) return QStringLiteral("thick");
    return fallback;
}

static int mmToTwips(double mm)
{
    return qRound(mm * 1440.0 / 25.4);
}

static int ptToTwips(double pt)
{
    return qRound(pt * 20.0);
}

static QString normAlign(const QString &raw, const QString &fallback = QStringLiteral("left"))
{
    const QString a = raw.trimmed().toLower();
    if (a == QStringLiteral("left") || a == QStringLiteral("start")) return QStringLiteral("left");
    if (a == QStringLiteral("right") || a == QStringLiteral("end")) return QStringLiteral("right");
    if (a == QStringLiteral("center") || a == QStringLiteral("centre")) return QStringLiteral("center");
    if (a == QStringLiteral("both") || a == QStringLiteral("justify") || a == QStringLiteral("justified")) return QStringLiteral("both");
    return fallback;
}

struct EmbeddedImage {
    QString rId;
    QString fileName;   // stored under word/media/<fileName>
    QString ext;        // "png" or "jpg"
    QByteArray data;
    qint64 cxEmu = 0;
    qint64 cyEmu = 0;
};

struct EmbeddedHyperlink {
    QString rId;
    QString url;
};

struct PageGeom {
    QString paperSize = QStringLiteral("A4"); // "A4", "A3", "A5", "Letter", "Legal"
    bool landscape = false;
    bool hasCustomMargins = false;
    int marTop = 850;
    int marRight = 567;
    int marBottom = 850;
    int marLeft = 1134;
    int columns = 1;

    bool isA3() const { return paperSize.compare(QStringLiteral("A3"), Qt::CaseInsensitive) == 0; }
    bool isA5() const { return paperSize.compare(QStringLiteral("A5"), Qt::CaseInsensitive) == 0; }
    bool isLetter() const { return paperSize.compare(QStringLiteral("Letter"), Qt::CaseInsensitive) == 0; }
    bool isLegal() const { return paperSize.compare(QStringLiteral("Legal"), Qt::CaseInsensitive) == 0; }
    int portraitW() const {
        if (isA3()) return 16838;
        if (isA5()) return 8391;
        if (isLetter() || isLegal()) return 12240;
        return 11906; // A4
    }
    int portraitH() const {
        if (isA3()) return 23811;
        if (isA5()) return 11906;
        if (isLetter()) return 15840;
        if (isLegal()) return 20160;
        return 16838; // A4
    }
    int pageW() const { return landscape ? portraitH() : portraitW(); }
    int pageH() const { return landscape ? portraitW() : portraitH(); }
    // Body width inside margins (GOST defaults or custom margins)
    int bodyW() const {
        if (hasCustomMargins) return qMax(2000, pageW() - marLeft - marRight);
        return pageW() - 1417 - 567;
    }
    int contentW(bool includeGostFrame) const {
        if (includeGostFrame) return pageW() - 1417 - 567;
        return hasCustomMargins ? qMax(2000, pageW() - marLeft - marRight) : (pageW() - 1134 - 567);
    }
    // Exact stamp tblInd aligning 10482-twip (185mm) stamp flush with right GOST border (bodyW + 280)
    // compensating for Word's tblCellMar.left = 35 dxa border offset
    int stampTblInd() const { return (bodyW() + 280) - 10482 + 35; }
    double maxImgWidthMm() const { return qMax(40.0, (contentW(true) * 25.4 / 1440.0) - 4.0); }
    double maxImgHeightMm() const {
        const double hMm = (pageH() - (hasCustomMargins ? (marTop + marBottom) : 1701)) * 25.4 / 1440.0;
        return qMax(40.0, hMm - 42.0);
    }
    bool operator==(const PageGeom &o) const {
        return paperSize.compare(o.paperSize, Qt::CaseInsensitive) == 0 &&
               landscape == o.landscape &&
               hasCustomMargins == o.hasCustomMargins &&
               (!hasCustomMargins || (marTop == o.marTop && marRight == o.marRight && marBottom == o.marBottom && marLeft == o.marLeft)) &&
               columns == o.columns;
    }
    bool operator!=(const PageGeom &o) const { return !(*this == o); }
};

struct ExtraFooterPart {
    QString rId;
    QString fileName; // e.g. "footer3.xml"
    PageGeom geom;
};

struct TocEntry {
    int level = 1;
    QString text;
};

struct RenderContext {
    bool landscape = false;
    PageGeom currentGeom;
    bool includeGostFrame = true;
    QString defaultFont = QStringLiteral("Times New Roman");
    int defaultHalfPt = 24;
    QString defaultColor;
    QString headingColor;
    QString defaultHeaderFill; // Empty by default = white GOST 2.105 / GOST R 21.101 table header
    int nextImgIndex = 1;
    int nextRelIdNum = 20;
    int nextDocPrId = 100;
    int nextFooterNum = 3;
    QList<EmbeddedImage> images;
    QList<EmbeddedHyperlink> hyperlinks;
    QList<ExtraFooterPart> extraFooters;
    QList<TocEntry> tocHeadings;
    QStringList warnings;
    int blocksRendered = 0;
    int tablesRendered = 0;
    int rowsWritten = 0;
    int imagesEmbedded = 0;
    int pagesRendered = 1;
    int sectionsRendered = 1;
};

static void detectDefaultFontFromWorkDir(const QString &workDir, QString &fontOut, int &halfPtOut)
{
    QFile sf(workDir + QStringLiteral("/word/styles.xml"));
    QDomDocument sdom;
    if (!sf.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContentPreserveSpaces(sdom, &sf)) {
        return;
    }
    QString foundFont;
    int foundHalfPt = 0;

    auto extractFromRPr = [&](const QDomElement &rPr) {
        if (rPr.isNull()) return;
        if (foundFont.isEmpty()) {
            const QDomElement rf = rPr.firstChildElement(QStringLiteral("w:rFonts"));
            if (!rf.isNull()) {
                QString fn = rf.attribute(QStringLiteral("w:ascii")).trimmed();
                if (fn.isEmpty()) fn = rf.attribute(QStringLiteral("w:hAnsi")).trimmed();
                if (!fn.isEmpty()) foundFont = fn;
            }
        }
        if (foundHalfPt <= 0) {
            const QDomElement sz = rPr.firstChildElement(QStringLiteral("w:sz"));
            if (!sz.isNull()) {
                const int v = sz.attribute(QStringLiteral("w:val")).toInt();
                if (v >= 8 && v <= 144) foundHalfPt = v;
            }
        }
    };

    const QDomNodeList styles = sdom.elementsByTagName(QStringLiteral("w:style"));
    for (int i = 0; i < styles.count(); ++i) {
        const QDomElement st = styles.at(i).toElement();
        if (st.attribute(QStringLiteral("w:type")) != QStringLiteral("paragraph")) continue;
        const bool isNormal = st.attribute(QStringLiteral("w:styleId")).compare(QStringLiteral("Normal"), Qt::CaseInsensitive) == 0 ||
                              st.attribute(QStringLiteral("w:default")) == QStringLiteral("1");
        if (isNormal) extractFromRPr(st.firstChildElement(QStringLiteral("w:rPr")));
    }
    const QDomNodeList docDefs = sdom.elementsByTagName(QStringLiteral("w:rPrDefault"));
    if (docDefs.count() > 0) {
        extractFromRPr(docDefs.at(0).toElement().firstChildElement(QStringLiteral("w:rPr")));
    }
    if (!foundFont.isEmpty()) fontOut = foundFont;
    if (foundHalfPt > 0) halfPtOut = foundHalfPt;
}

static void applyCustomMarginsAndCols(const QJsonObject &obj, PageGeom &geom)
{
    if (obj.contains(QStringLiteral("margins_mm"))) {
        const QJsonValue mv = obj.value(QStringLiteral("margins_mm"));
        if (mv.isObject()) {
            const QJsonObject mo = mv.toObject();
            geom.hasCustomMargins = true;
            if (mo.contains(QStringLiteral("top"))) geom.marTop = qMax(0, mmToTwips(mo.value(QStringLiteral("top")).toDouble(15.0)));
            if (mo.contains(QStringLiteral("bottom"))) geom.marBottom = qMax(0, mmToTwips(mo.value(QStringLiteral("bottom")).toDouble(15.0)));
            if (mo.contains(QStringLiteral("left"))) geom.marLeft = qMax(0, mmToTwips(mo.value(QStringLiteral("left")).toDouble(20.0)));
            if (mo.contains(QStringLiteral("right"))) geom.marRight = qMax(0, mmToTwips(mo.value(QStringLiteral("right")).toDouble(10.0)));
        } else if (mv.isDouble()) {
            const int tw = qMax(0, mmToTwips(mv.toDouble(15.0)));
            geom.hasCustomMargins = true;
            geom.marTop = geom.marBottom = geom.marLeft = geom.marRight = tw;
        }
    }
    if (obj.contains(QStringLiteral("columns"))) {
        geom.columns = qBound(1, obj.value(QStringLiteral("columns")).toInt(1), 3);
    }
}

static bool loadImageForWord(const QString &filePath, double requestedWidthMm, RenderContext &ctx, EmbeddedImage &out)
{
    if (filePath.trimmed().isEmpty() || !QFileInfo::exists(filePath)) {
        ctx.warnings.append(QStringLiteral("Изображение не найдено: %1").arg(filePath));
        return false;
    }

    QImageReader reader(filePath);
    reader.setAutoTransform(true);
    const QImage img = reader.read();
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
        ctx.warnings.append(QStringLiteral("Не удалось декодировать изображение %1: %2").arg(filePath, reader.errorString()));
        return false;
    }

    const QString srcExt = QFileInfo(filePath).suffix().toLower();
    const bool noTransform = (reader.transformation() == QImageIOHandler::TransformationNone);
    QByteArray bytes;
    QString targetExt = QStringLiteral("png");

    if (noTransform && (srcExt == QStringLiteral("jpg") || srcExt == QStringLiteral("jpeg")) && QFileInfo(filePath).size() <= 10 * 1024 * 1024) {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly)) {
            bytes = f.readAll();
            targetExt = QStringLiteral("jpg");
        }
    } else if (noTransform && srcExt == QStringLiteral("png") && QFileInfo(filePath).size() <= 10 * 1024 * 1024) {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly)) {
            bytes = f.readAll();
            targetExt = QStringLiteral("png");
        }
    }

    if (bytes.isEmpty()) {
        QImage scaled = img;
        if (scaled.width() > 2400 || scaled.height() > 2400) {
            scaled = scaled.scaled(2400, 2400, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        QBuffer buf(&bytes);
        buf.open(QIODevice::WriteOnly);
        if (!scaled.save(&buf, "PNG")) {
            ctx.warnings.append(QStringLiteral("Не удалось закодировать изображение %1 в PNG.").arg(filePath));
            return false;
        }
        targetExt = QStringLiteral("png");
    }

    const double maxWidthMm = ctx.currentGeom.maxImgWidthMm();
    const double maxHeightMm = ctx.currentGeom.maxImgHeightMm();
    double wMm = requestedWidthMm > 5.0
        ? requestedWidthMm
        : qMin(maxWidthMm, qMax(60.0, img.width() * 25.4 / 96.0));
    double hMm = wMm * static_cast<double>(img.height()) / static_cast<double>(img.width());

    if (wMm > maxWidthMm) {
        const double ratio = maxWidthMm / wMm;
        wMm *= ratio;
        hMm *= ratio;
    }
    if (hMm > maxHeightMm) {
        const double ratio = maxHeightMm / hMm;
        wMm *= ratio;
        hMm *= ratio;
    }

    out.rId = QStringLiteral("rId%1").arg(ctx.nextRelIdNum++);
    out.ext = targetExt;
    out.fileName = QStringLiteral("image%1.%2").arg(ctx.nextImgIndex++).arg(targetExt);
    out.data = bytes;
    out.cxEmu = qMax<qint64>(360000, qRound64(wMm * 36000.0));
    out.cyEmu = qMax<qint64>(360000, qRound64(hMm * 36000.0));
    return true;
}

struct RunStyle {
    QString fontName;
    int halfPtSize = 24;
    bool hasFontSize = false;
    bool bold = false;
    bool hasBold = false;
    bool italic = false;
    bool hasItalic = false;
    QString underline; // "", "none", "single", "double", "dotted", "dash", "wave", "thick", "words"
    bool strike = false;
    bool hasStrike = false;
    bool allCaps = false;
    bool hasAllCaps = false;
    bool smallCaps = false;
    bool hasSmallCaps = false;
    QString color;     // "RRGGBB" or "auto"
    QString highlight; // ST_HighlightColor or "none"
    QString shading;   // "RRGGBB" or "none"
    QString vertAlign; // "superscript", "subscript"
};

static RunStyle parseRunStyleFromObject(const QJsonObject &obj, const RunStyle &baseStyle)
{
    RunStyle st = baseStyle;
    const QString rawFont = obj.contains(QStringLiteral("font_name"))
        ? obj.value(QStringLiteral("font_name")).toString().trimmed()
        : obj.value(QStringLiteral("font")).toString().trimmed();
    if (!rawFont.isEmpty()) st.fontName = rawFont;

    if (obj.contains(QStringLiteral("font_size_pt")) && obj.value(QStringLiteral("font_size_pt")).isDouble()) {
        st.halfPtSize = qBound(10, qRound(obj.value(QStringLiteral("font_size_pt")).toDouble(12.0) * 2.0), 144);
        st.hasFontSize = true;
    }
    if (obj.contains(QStringLiteral("bold")) && obj.value(QStringLiteral("bold")).isBool()) {
        st.bold = obj.value(QStringLiteral("bold")).toBool();
        st.hasBold = true;
    }
    if (obj.contains(QStringLiteral("italic")) && obj.value(QStringLiteral("italic")).isBool()) {
        st.italic = obj.value(QStringLiteral("italic")).toBool();
        st.hasItalic = true;
    }
    if (obj.contains(QStringLiteral("underline"))) {
        const QString u = normalizeUnderlineVal(obj.value(QStringLiteral("underline")));
        if (!u.isEmpty()) st.underline = u;
    }
    if (obj.contains(QStringLiteral("strike")) && obj.value(QStringLiteral("strike")).isBool()) {
        st.strike = obj.value(QStringLiteral("strike")).toBool();
        st.hasStrike = true;
    }
    if (obj.contains(QStringLiteral("all_caps")) && obj.value(QStringLiteral("all_caps")).isBool()) {
        st.allCaps = obj.value(QStringLiteral("all_caps")).toBool();
        st.hasAllCaps = true;
    }
    if (obj.contains(QStringLiteral("small_caps")) && obj.value(QStringLiteral("small_caps")).isBool()) {
        st.smallCaps = obj.value(QStringLiteral("small_caps")).toBool();
        st.hasSmallCaps = true;
    }
    const QString rawColor = obj.contains(QStringLiteral("color"))
        ? obj.value(QStringLiteral("color")).toString()
        : obj.value(QStringLiteral("text_color")).toString();
    if (!rawColor.trimmed().isEmpty()) {
        const QString c = normalizeHexColor(rawColor, false);
        if (!c.isEmpty()) st.color = c;
    }
    if (obj.contains(QStringLiteral("highlight"))) {
        QString fallbackShd;
        const QString hl = normalizeHighlightColor(obj.value(QStringLiteral("highlight")).toString(), fallbackShd);
        if (!hl.isEmpty()) {
            st.highlight = hl;
        } else if (!fallbackShd.isEmpty()) {
            st.shading = fallbackShd;
        }
    }
    const QString rawShd = obj.contains(QStringLiteral("shading"))
        ? obj.value(QStringLiteral("shading")).toString()
        : obj.value(QStringLiteral("bg_color")).toString();
    if (!rawShd.trimmed().isEmpty()) {
        const QString lowShd = rawShd.trimmed().toLower();
        if (lowShd == QStringLiteral("none") || lowShd == QStringLiteral("transparent")) {
            st.shading = QStringLiteral("none");
        } else {
            const QString hx = normalizeHexColor(rawShd, false);
            if (!hx.isEmpty() && hx != QStringLiteral("auto")) st.shading = hx;
        }
    }
    if (obj.contains(QStringLiteral("vert_align"))) {
        const QString va = obj.value(QStringLiteral("vert_align")).toString().trimmed().toLower();
        if (va == QStringLiteral("superscript") || va == QStringLiteral("sup")) st.vertAlign = QStringLiteral("superscript");
        else if (va == QStringLiteral("subscript") || va == QStringLiteral("sub")) st.vertAlign = QStringLiteral("subscript");
    }
    return st;
}

// Strict ECMA-376 CT_RPr child order:
// rFonts -> b -> bCs -> i -> iCs -> caps -> smallCaps -> strike -> color -> sz -> szCs -> highlight -> u -> shd -> vertAlign
static QString makeStyledRunXml(const QString &text, const RunStyle &st, const QString &fallbackFont)
{
    if (text.isEmpty()) return QString();
    const QString font = st.fontName.isEmpty() ? (fallbackFont.isEmpty() ? QStringLiteral("Times New Roman") : fallbackFont) : st.fontName;
    const QString escFont = xmlEsc(font);
    QString r = QStringLiteral("<w:r><w:rPr>"
                               "<w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:cs=\"%1\"/>").arg(escFont);
    if (st.bold) r += QStringLiteral("<w:b/><w:bCs/>");
    else if (st.hasBold) r += QStringLiteral("<w:b w:val=\"0\"/><w:bCs w:val=\"0\"/>");
    if (st.italic) r += QStringLiteral("<w:i/><w:iCs/>");
    else if (st.hasItalic) r += QStringLiteral("<w:i w:val=\"0\"/><w:iCs w:val=\"0\"/>");
    if (st.allCaps) r += QStringLiteral("<w:caps/>");
    else if (st.hasAllCaps) r += QStringLiteral("<w:caps w:val=\"0\"/>");
    if (st.smallCaps) r += QStringLiteral("<w:smallCaps/>");
    else if (st.hasSmallCaps) r += QStringLiteral("<w:smallCaps w:val=\"0\"/>");
    if (st.strike) r += QStringLiteral("<w:strike/>");
    else if (st.hasStrike) r += QStringLiteral("<w:strike w:val=\"0\"/>");
    if (!st.color.isEmpty()) r += QStringLiteral("<w:color w:val=\"%1\"/>").arg(xmlEsc(st.color));
    r += QStringLiteral("<w:sz w:val=\"%1\"/><w:szCs w:val=\"%1\"/>").arg(st.halfPtSize);
    if (!st.highlight.isEmpty() && st.highlight != QStringLiteral("none")) {
        r += QStringLiteral("<w:highlight w:val=\"%1\"/>").arg(xmlEsc(st.highlight));
    }
    if (!st.underline.isEmpty() && st.underline != QStringLiteral("none")) {
        r += QStringLiteral("<w:u w:val=\"%1\"/>").arg(xmlEsc(st.underline));
    }
    if (!st.shading.isEmpty() && st.shading != QStringLiteral("none")) {
        r += QStringLiteral("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"%1\"/>").arg(xmlEsc(st.shading));
    }
    if (!st.vertAlign.isEmpty()) r += QStringLiteral("<w:vertAlign w:val=\"%1\"/>").arg(xmlEsc(st.vertAlign));
    r += QStringLiteral("</w:rPr><w:t xml:space=\"preserve\">%1</w:t></w:r>").arg(xmlEsc(text));
    return r;
}

// Backward-compatible helper used by TOC/internal callers
static QString makeStyledRunXml(const QString &text, bool bold, bool italic, bool strike,
                                int halfPtSize, const QString &vertAlign = QString())
{
    RunStyle st;
    st.bold = bold;
    st.italic = italic;
    st.strike = strike;
    st.halfPtSize = halfPtSize;
    st.vertAlign = vertAlign;
    return makeStyledRunXml(text, st, QStringLiteral("Times New Roman"));
}

// Parses inline typography: **bold**, *italic*, ~~strike~~, ++underline++, ^{sup}, _{sub},
// {color:#HEX|name}...{/color}, {bg:#HEX|name}...{/bg}
static QString renderRichRunsXml(const QString &text, const RunStyle &baseStyle, bool parseInline, const QString &fallbackFont)
{
    if (!parseInline || text.isEmpty()) {
        return makeStyledRunXml(text, baseStyle, fallbackFont);
    }
    QString out;
    QString buf;
    const int n = text.size();
    int i = 0;

    auto flush = [&]() {
        if (!buf.isEmpty()) {
            out += makeStyledRunXml(buf, baseStyle, fallbackFont);
            buf.clear();
        }
    };

    while (i < n) {
        // 1. {color:...}...{/color}
        if (i + 8 < n && text.mid(i, 7) == QLatin1String("{color:")) {
            const int closeOpen = text.indexOf(QLatin1Char('}'), i + 7);
            const int closeTag = closeOpen > i ? text.indexOf(QLatin1String("{/color}"), closeOpen + 1) : -1;
            if (closeOpen > i + 7 && closeTag > closeOpen) {
                const QString colVal = normalizeHexColor(text.mid(i + 7, closeOpen - (i + 7)), false);
                if (!colVal.isEmpty()) {
                    flush();
                    RunStyle sub = baseStyle;
                    sub.color = colVal;
                    out += renderRichRunsXml(text.mid(closeOpen + 1, closeTag - (closeOpen + 1)), sub, true, fallbackFont);
                    i = closeTag + 8;
                    continue;
                }
            }
        }
        // 2. {bg:...}...{/bg}
        if (i + 5 < n && text.mid(i, 4) == QLatin1String("{bg:")) {
            const int closeOpen = text.indexOf(QLatin1Char('}'), i + 4);
            const int closeTag = closeOpen > i ? text.indexOf(QLatin1String("{/bg}"), closeOpen + 1) : -1;
            if (closeOpen > i + 4 && closeTag > closeOpen) {
                QString shdHex;
                const QString hl = normalizeHighlightColor(text.mid(i + 4, closeOpen - (i + 4)), shdHex);
                if (!hl.isEmpty() || !shdHex.isEmpty()) {
                    flush();
                    RunStyle sub = baseStyle;
                    if (!hl.isEmpty()) sub.highlight = hl;
                    else sub.shading = shdHex;
                    out += renderRichRunsXml(text.mid(closeOpen + 1, closeTag - (closeOpen + 1)), sub, true, fallbackFont);
                    i = closeTag + 5;
                    continue;
                }
            }
        }
        // 3. Superscript ^{...}
        if (i + 2 < n && text[i] == '^' && text[i + 1] == '{') {
            const int end = text.indexOf('}', i + 2);
            if (end > i + 2) {
                flush();
                RunStyle sub = baseStyle;
                sub.vertAlign = QStringLiteral("superscript");
                out += makeStyledRunXml(text.mid(i + 2, end - i - 2), sub, fallbackFont);
                i = end + 1;
                continue;
            }
        }
        // 4. Subscript _{...}
        if (i + 2 < n && text[i] == '_' && text[i + 1] == '{') {
            const int end = text.indexOf('}', i + 2);
            if (end > i + 2) {
                flush();
                RunStyle sub = baseStyle;
                sub.vertAlign = QStringLiteral("subscript");
                out += makeStyledRunXml(text.mid(i + 2, end - i - 2), sub, fallbackFont);
                i = end + 1;
                continue;
            }
        }
        // 5. Bold **...**
        if (i + 3 < n && text[i] == '*' && text[i + 1] == '*') {
            const int end = text.indexOf(QStringLiteral("**"), i + 2);
            if (end > i + 2) {
                flush();
                RunStyle sub = baseStyle;
                sub.bold = true;
                sub.hasBold = true;
                out += renderRichRunsXml(text.mid(i + 2, end - i - 2), sub, true, fallbackFont);
                i = end + 2;
                continue;
            }
        }
        // 6. Underline ++...++
        if (i + 3 < n && text[i] == '+' && text[i + 1] == '+') {
            const int end = text.indexOf(QStringLiteral("++"), i + 2);
            if (end > i + 2) {
                flush();
                RunStyle sub = baseStyle;
                sub.underline = QStringLiteral("single");
                out += renderRichRunsXml(text.mid(i + 2, end - i - 2), sub, true, fallbackFont);
                i = end + 2;
                continue;
            }
        }
        // 7. Strikethrough ~~...~~
        if (i + 3 < n && text[i] == '~' && text[i + 1] == '~') {
            const int end = text.indexOf(QStringLiteral("~~"), i + 2);
            if (end > i + 2) {
                flush();
                RunStyle sub = baseStyle;
                sub.strike = true;
                sub.hasStrike = true;
                out += renderRichRunsXml(text.mid(i + 2, end - i - 2), sub, true, fallbackFont);
                i = end + 2;
                continue;
            }
        }
        // 8. Italic *...* (never split numeric/engineering dimensions like 50*50*5 or L100*63*8)
        if (i + 2 < n && text[i] == '*' && !text[i + 1].isSpace() && text[i + 1] != '*') {
            const bool prevAlnum = (i > 0 && text[i - 1].isLetterOrNumber());
            const int end = text.indexOf('*', i + 1);
            if (!prevAlnum && end > i + 1 && !text[end - 1].isSpace()) {
                const bool nextAlnum = (end + 1 < n && text[end + 1].isLetterOrNumber());
                if (!nextAlnum) {
                    flush();
                    RunStyle sub = baseStyle;
                    sub.italic = true;
                    sub.hasItalic = true;
                    out += renderRichRunsXml(text.mid(i + 1, end - i - 1), sub, true, fallbackFont);
                    i = end + 1;
                    continue;
                }
            }
        }
        buf += text[i++];
    }
    flush();
    return out;
}

static QString renderRichRunsXml(const QString &text, bool baseBold, bool baseItalic, int halfPtSize, bool parseInline = true)
{
    RunStyle st;
    st.bold = baseBold;
    st.italic = baseItalic;
    st.halfPtSize = halfPtSize;
    return renderRichRunsXml(text, st, parseInline, QStringLiteral("Times New Roman"));
}

static QString renderRunsArrayXml(const QJsonArray &runsArr, const RunStyle &baseStyle, RenderContext &ctx)
{
    QString out;
    for (const QJsonValue &rv : runsArr) {
        if (rv.isString()) {
            out += makeStyledRunXml(sanitizeDocText(rv.toString()), baseStyle, ctx.defaultFont);
            continue;
        }
        if (!rv.isObject()) continue;
        const QJsonObject ro = rv.toObject();
        const QString text = sanitizeDocText(ro.value(QStringLiteral("text")).toVariant().toString());
        if (text.isEmpty()) continue;
        RunStyle st = parseRunStyleFromObject(ro, baseStyle);
        const QString url = ro.value(QStringLiteral("url")).toString().trimmed();
        if (!url.isEmpty()) {
            if (st.color.isEmpty()) st.color = QStringLiteral("0563C1");
            if (st.underline.isEmpty()) st.underline = QStringLiteral("single");
            const QString rId = QStringLiteral("rId%1").arg(ctx.nextRelIdNum++);
            ctx.hyperlinks.append({rId, url});
            out += QStringLiteral("<w:hyperlink r:id=\"%1\">%2</w:hyperlink>")
                       .arg(xmlEsc(rId), makeStyledRunXml(text, st, ctx.defaultFont));
        } else {
            out += makeStyledRunXml(text, st, ctx.defaultFont);
        }
    }
    return out;
}

static QString renderParagraphBordersXml(const QJsonValue &borderVal)
{
    if (borderVal.isNull() || borderVal.isUndefined()) return QString();
    QString style = QStringLiteral("single");
    QString color = QStringLiteral("000000");
    int sz = 6; // 0.75pt (in eighths of a point)
    int space = 4;
    bool top = false, bottom = false, left = false, right = false;

    if (borderVal.isString()) {
        const QString b = borderVal.toString().trimmed().toLower();
        if (b.isEmpty() || b == QStringLiteral("none")) return QString();
        if (b == QStringLiteral("box") || b == QStringLiteral("all")) {
            top = bottom = left = right = true;
        } else if (b == QStringLiteral("left")) {
            left = true;
            sz = 18; // 2.25pt accent bar
            space = 8;
        } else if (b == QStringLiteral("bottom")) {
            bottom = true;
        } else if (b == QStringLiteral("top")) {
            top = true;
        } else {
            return QString();
        }
    } else if (borderVal.isObject()) {
        const QJsonObject bo = borderVal.toObject();
        style = normalizeBorderStyle(bo.value(QStringLiteral("style")).toString(), QStringLiteral("single"));
        if (style == QStringLiteral("none")) return QString();
        const QString c = normalizeHexColor(bo.value(QStringLiteral("color")).toString(), false);
        if (!c.isEmpty() && c != QStringLiteral("auto")) color = c;
        if (bo.contains(QStringLiteral("size_pt"))) {
            sz = qBound(2, qRound(bo.value(QStringLiteral("size_pt")).toDouble(0.75) * 8.0), 96);
        }
        if (bo.contains(QStringLiteral("space_pt"))) {
            space = qBound(0, qRound(bo.value(QStringLiteral("space_pt")).toDouble(4.0)), 31);
        }
        const QJsonValue sidesV = bo.value(QStringLiteral("sides"));
        if (sidesV.isArray()) {
            for (const QJsonValue &sv : sidesV.toArray()) {
                const QString s = sv.toString().trimmed().toLower();
                if (s == QStringLiteral("top")) top = true;
                else if (s == QStringLiteral("bottom")) bottom = true;
                else if (s == QStringLiteral("left")) left = true;
                else if (s == QStringLiteral("right")) right = true;
                else if (s == QStringLiteral("all") || s == QStringLiteral("box")) top = bottom = left = right = true;
            }
        } else if (sidesV.isString()) {
            const QString s = sidesV.toString().trimmed().toLower();
            if (s == QStringLiteral("top")) top = true;
            else if (s == QStringLiteral("bottom")) bottom = true;
            else if (s == QStringLiteral("left")) left = true;
            else if (s == QStringLiteral("right")) right = true;
            else top = bottom = left = right = true;
        } else {
            top = bottom = left = right = true;
        }
    } else {
        return QString();
    }

    if (!top && !bottom && !left && !right) return QString();
    auto edge = [&](const char *tag) {
        return QStringLiteral("<w:%1 w:val=\"%2\" w:sz=\"%3\" w:space=\"%4\" w:color=\"%5\"/>")
            .arg(QLatin1String(tag), style).arg(sz).arg(space).arg(color);
    };
    QString xml = QStringLiteral("<w:pBdr>");
    if (top) xml += edge("top");
    if (left) xml += edge("left");
    if (bottom) xml += edge("bottom");
    if (right) xml += edge("right");
    xml += QStringLiteral("</w:pBdr>");
    return xml;
}

struct ParagraphStyle {
    QString styleId;
    QString align = QStringLiteral("left");
    int spaceBefore = 0;
    int spaceAfter = 100;
    int lineSpacing = 276;
    int firstLineIndentDxa = 0;
    int leftIndentDxa = 0;
    int rightIndentDxa = 0;
    int hangingDxa = 0;
    bool keepNext = false;
    bool keepLines = false;
    bool pageBreakBefore = false;
    QString shading;
    QString bordersXml;
};

// Strict ECMA-376 CT_PPr order: pStyle -> keepNext -> keepLines -> pageBreakBefore -> pBdr -> shd -> spacing -> ind -> jc
static QString renderParagraphXml(const QString &innerRunsXml, const ParagraphStyle &ps)
{
    QString xml = QStringLiteral("<w:p><w:pPr>");
    if (!ps.styleId.isEmpty()) xml += QStringLiteral("<w:pStyle w:val=\"%1\"/>").arg(xmlEsc(ps.styleId));
    if (ps.keepNext) xml += QStringLiteral("<w:keepNext/>");
    if (ps.keepLines) xml += QStringLiteral("<w:keepLines/>");
    if (ps.pageBreakBefore) xml += QStringLiteral("<w:pageBreakBefore/>");
    if (!ps.bordersXml.isEmpty()) xml += ps.bordersXml;
    if (!ps.shading.isEmpty() && ps.shading != QStringLiteral("none")) {
        xml += QStringLiteral("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"%1\"/>").arg(xmlEsc(ps.shading));
    }
    xml += QStringLiteral("<w:spacing w:before=\"%1\" w:after=\"%2\" w:line=\"%3\" w:lineRule=\"auto\"/>")
               .arg(ps.spaceBefore).arg(ps.spaceAfter).arg(ps.lineSpacing);
    if (ps.firstLineIndentDxa > 0 || ps.leftIndentDxa > 0 || ps.rightIndentDxa > 0 || ps.hangingDxa > 0) {
        xml += QStringLiteral("<w:ind");
        if (ps.leftIndentDxa > 0) xml += QStringLiteral(" w:left=\"%1\"").arg(ps.leftIndentDxa);
        if (ps.rightIndentDxa > 0) xml += QStringLiteral(" w:right=\"%1\"").arg(ps.rightIndentDxa);
        if (ps.hangingDxa > 0) xml += QStringLiteral(" w:hanging=\"%1\"").arg(ps.hangingDxa);
        else if (ps.firstLineIndentDxa > 0) xml += QStringLiteral(" w:firstLine=\"%1\"").arg(ps.firstLineIndentDxa);
        xml += QStringLiteral("/>");
    }
    xml += QStringLiteral("<w:jc w:val=\"%1\"/>").arg(normAlign(ps.align));
    xml += QStringLiteral("</w:pPr>%1</w:p>\n").arg(innerRunsXml);
    return xml;
}

static QString renderSingleParagraphXml(const QString &text,
                                        bool bold,
                                        bool italic,
                                        int halfPtSize,
                                        const QString &align = QStringLiteral("left"),
                                        int spaceBefore = 0,
                                        int spaceAfter = 100,
                                        int firstLineIndentDxa = 0,
                                        int leftIndentDxa = 0,
                                        int hangingDxa = 0,
                                        bool keepNext = false,
                                        int lineSpacing = 276,
                                        const QString &styleId = QString(),
                                        bool parseInline = true)
{
    ParagraphStyle ps;
    ps.styleId = styleId;
    ps.align = align;
    ps.spaceBefore = spaceBefore;
    ps.spaceAfter = spaceAfter;
    ps.lineSpacing = lineSpacing;
    ps.firstLineIndentDxa = firstLineIndentDxa;
    ps.leftIndentDxa = leftIndentDxa;
    ps.hangingDxa = hangingDxa;
    ps.keepNext = keepNext;
    RunStyle rs;
    rs.bold = bold;
    rs.italic = italic;
    rs.halfPtSize = halfPtSize;
    return renderParagraphXml(renderRichRunsXml(sanitizeDocText(text), rs, parseInline, QStringLiteral("Times New Roman")), ps);
}

static QString renderMultiLineParagraphXml(const QString &text,
                                           bool bold,
                                           bool italic,
                                           int halfPtSize,
                                           const QString &align,
                                           int spaceBefore,
                                           int spaceAfter,
                                           bool indentFirstLine,
                                           bool parseInline = true)
{
    QString out;
    const QString cleanText = sanitizeDocText(text);
    const QStringList lines = cleanText.split('\n');
    const int indentDxa = indentFirstLine ? 709 : 0; // 12.5 mm per GOST 2.105
    for (int i = 0; i < lines.size(); ++i) {
        const QString ln = lines[i].trimmed();
        if (ln.isEmpty() && lines.size() > 1) continue;
        out += renderSingleParagraphXml(ln, bold, italic, halfPtSize, align,
                                        i == 0 ? spaceBefore : 0,
                                        spaceAfter, indentDxa, 0, 0, false, 276, QString(), parseInline);
    }
    return out;
}

static QString renderPageBreakXml()
{
    return QStringLiteral("<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\"/></w:pPr><w:r><w:br w:type=\"page\"/></w:r></w:p>\n");
}

static QString renderImageBlockXml(const QJsonObject &obj, RenderContext &ctx)
{
    const QString filePath = obj.value("file_path").toString().trimmed();
    const double widthMm = obj.value("width_mm").toDouble(0.0);
    const QString caption = obj.value("caption").toString().trimmed();

    EmbeddedImage img;
    if (!loadImageForWord(filePath, widthMm, ctx, img)) {
        if (!caption.isEmpty()) {
            return renderSingleParagraphXml(
                QStringLiteral("[Изображение недоступно: %1]").arg(caption),
                false, true, 20, QStringLiteral("center"), 60, 100);
        }
        return QString();
    }

    ctx.images.append(img);
    ctx.imagesEmbedded++;
    const int docPrId = ctx.nextDocPrId++;
    const QString align = normAlign(obj.value("align").toString(), QStringLiteral("center"));

    QString xml;
    xml += QStringLiteral("<w:p><w:pPr>");
    if (!caption.isEmpty()) xml += QStringLiteral("<w:keepNext/>");
    xml += QStringLiteral("<w:spacing w:before=\"120\" w:after=\"%1\"/>").arg(caption.isEmpty() ? 120 : 60);
    xml += QStringLiteral("<w:jc w:val=\"%1\"/></w:pPr>").arg(align);
    xml += QStringLiteral(
        "<w:r><w:drawing>"
        "<wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\">"
        "<wp:extent cx=\"%1\" cy=\"%2\"/>"
        "<wp:effectExtent l=\"0\" t=\"0\" r=\"0\" b=\"0\"/>"
        "<wp:docPr id=\"%3\" name=\"Picture %3\"/>"
        "<wp:cNvGraphicFramePr><a:graphicFrameLocks noChangeAspect=\"1\"/></wp:cNvGraphicFramePr>"
        "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:pic>"
        "<pic:nvPicPr><pic:cNvPr id=\"0\" name=\"%4\"/><pic:cNvPicPr/></pic:nvPicPr>"
        "<pic:blipFill><a:blip r:embed=\"%5\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
        "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"%1\" cy=\"%2\"/></a:xfrm>"
        "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
        "</pic:pic>"
        "</a:graphicData></a:graphic>"
        "</wp:inline>"
        "</w:drawing></w:r></w:p>\n")
        .arg(img.cxEmu)
        .arg(img.cyEmu)
        .arg(docPrId)
        .arg(xmlEsc(img.fileName))
        .arg(img.rId);

    if (!caption.isEmpty()) {
        xml += renderSingleParagraphXml(caption, false, false, 22, QStringLiteral("center"), 0, 140);
    }
    return xml;
}

struct TableCellSpec {
    QString text;
    QJsonArray runs;
    int colspan = 1;
    int rowspan = 1;
    bool hasBold = false;
    bool bold = false;
    bool hasItalic = false;
    bool italic = false;
    bool hasStrike = false;
    bool strike = false;
    QString underline;
    QString fontName;
    int halfPtSize = 0;
    QString color;
    QString highlight;
    QString textShading;
    QString align;
    QString vAlign; // "top", "center", "bottom"
    QString fill;
};

static TableCellSpec parseTableCellSpec(const QJsonValue &v)
{
    TableCellSpec c;
    if (v.isObject()) {
        const QJsonObject o = v.toObject();
        c.text = sanitizeDocText(o.value("text").toVariant().toString());
        if (o.value(QStringLiteral("runs")).isArray()) c.runs = o.value(QStringLiteral("runs")).toArray();
        c.colspan = qMax(1, o.contains("colspan") ? o.value("colspan").toInt(1) : o.value("col_span").toInt(1));
        c.rowspan = qMax(1, o.contains("rowspan") ? o.value("rowspan").toInt(1) : o.value("row_span").toInt(1));
        if (o.contains("bold") && o.value("bold").isBool()) { c.hasBold = true; c.bold = o.value("bold").toBool(false); }
        if (o.contains("italic") && o.value("italic").isBool()) { c.hasItalic = true; c.italic = o.value("italic").toBool(false); }
        if (o.contains("strike") && o.value("strike").isBool()) { c.hasStrike = true; c.strike = o.value("strike").toBool(false); }
        if (o.contains("underline")) c.underline = normalizeUnderlineVal(o.value("underline"));
        const QString rf = o.contains(QStringLiteral("font_name"))
            ? o.value(QStringLiteral("font_name")).toString().trimmed()
            : o.value(QStringLiteral("font")).toString().trimmed();
        if (!rf.isEmpty()) c.fontName = rf;
        if (o.contains(QStringLiteral("font_size_pt")) && o.value(QStringLiteral("font_size_pt")).isDouble()) {
            c.halfPtSize = qBound(10, qRound(o.value(QStringLiteral("font_size_pt")).toDouble(10.0) * 2.0), 144);
        }
        const QString rc = o.contains(QStringLiteral("color"))
            ? o.value(QStringLiteral("color")).toString()
            : o.value(QStringLiteral("text_color")).toString();
        if (!rc.trimmed().isEmpty()) c.color = normalizeHexColor(rc, false);
        if (o.contains(QStringLiteral("highlight"))) {
            QString fbShd;
            c.highlight = normalizeHighlightColor(o.value(QStringLiteral("highlight")).toString(), fbShd);
            if (!fbShd.isEmpty()) c.textShading = fbShd;
        }
        c.align = o.value("align").toString().trimmed();
        const QString va = o.value(QStringLiteral("v_align")).toString().trimmed().toLower();
        if (va == QStringLiteral("top") || va == QStringLiteral("center") || va == QStringLiteral("bottom")) {
            c.vAlign = va;
        }
        const QString rawFill = !o.value("fill").toString().trimmed().isEmpty()
                                    ? o.value("fill").toString()
                                    : o.value("shading").toString();
        c.fill = normalizeHexColor(rawFill, false);
    } else {
        c.text = sanitizeDocText(v.toVariant().toString());
    }
    return c;
}

// Strips inline markup (**bold**, *italic*, ~~strike~~, ^{sup}, _{sub}) for accurate visual width metrics
static QString stripInlineMarkupForMetrics(const QString &raw)
{
    QString out;
    out.reserve(raw.size());
    const int n = raw.size();
    int i = 0;
    while (i < n) {
        if (i + 2 < n && (raw[i] == '^' || raw[i] == '_') && raw[i + 1] == '{') {
            const int end = raw.indexOf('}', i + 2);
            if (end > i + 2) {
                out += raw.mid(i + 2, end - i - 2);
                i = end + 1;
                continue;
            }
        }
        if (i + 3 < n && ((raw[i] == '*' && raw[i + 1] == '*') || (raw[i] == '~' && raw[i + 1] == '~'))) {
            const QString delim = raw.mid(i, 2);
            const int end = raw.indexOf(delim, i + 2);
            if (end > i + 2) {
                out += raw.mid(i + 2, end - i - 2);
                i = end + 2;
                continue;
            }
        }
        if (i + 2 < n && raw[i] == '*' && !raw[i + 1].isSpace() && raw[i + 1] != '*') {
            const bool prevAlnum = (i > 0 && raw[i - 1].isLetterOrNumber());
            const int end = raw.indexOf('*', i + 1);
            if (!prevAlnum && end > i + 1 && !raw[end - 1].isSpace()) {
                const bool nextAlnum = (end + 1 < n && raw[end + 1].isLetterOrNumber());
                if (!nextAlnum) {
                    out += raw.mid(i + 1, end - i - 1);
                    i = end + 1;
                    continue;
                }
            }
        }
        out += raw[i++];
    }
    return out;
}

// Estimates rendered width in twips for Times New Roman (1 pt = 20 twips; 1 em = fontSizeHalfPt * 10 twips)
static int estimateTextWidthTwips(const QString &plain, int fontSizeHalfPt, bool bold)
{
    if (plain.isEmpty()) return 0;
    const double emTw = qMax(120.0, static_cast<double>(fontSizeHalfPt) * 10.0);
    double ems = 0.0;
    for (const QChar ch : plain) {
        if (ch.isSpace()) {
            ems += 0.28;
        } else if (ch.isDigit()) {
            ems += 0.52;
        } else {
            const ushort u = ch.unicode();
            if (u == '.' || u == ',' || u == ':' || u == ';' || u == '!' || u == '\'' || u == '"' ||
                u == '(' || u == ')' || u == '[' || u == ']' || u == '/' || u == '-' || u == '|' ||
                u == 'i' || u == 'l' || u == 'I' || u == 'j' || u == 't' || u == 'f' || u == 'r') {
                ems += 0.34;
            } else if (u == 0x2116 /* № */ || u == '%' || u == 'W' || u == 'M' ||
                       u == 0x0416 /* Ж */ || u == 0x0428 /* Ш */ || u == 0x0429 /* Щ */ ||
                       u == 0x041C /* М */ || u == 0x042E /* Ю */ || u == 0x0424 /* Ф */ ||
                       u == 0x0414 /* Д */ || u == 0x042B /* Ы */) {
                ems += 0.90;
            } else if (u == 'w' || u == 'm' ||
                       u == 0x0436 /* ж */ || u == 0x0448 /* ш */ || u == 0x0449 /* щ */ ||
                       u == 0x043C /* м */ || u == 0x044E /* ю */ || u == 0x0444 /* ф */ ||
                       u == 0x0434 /* д */ || u == 0x044B /* ы */) {
                ems += 0.74;
            } else if (ch.isUpper()) {
                ems += 0.72;
            } else {
                ems += 0.54;
            }
        }
    }
    const double boldMult = bold ? 1.08 : 1.0;
    return qRound(ems * emTw * boldMult * 1.06);
}

// Computes the widest unbreakable word/number/date token in a cell (keeps years "2026", dates "13.12.2026",
// short hyphenated tokens "п/п", "2025-2026" intact while letting long ciphers >10 chars wrap after '-'/'/')
static int maxUnbreakableTokenTwips(const QString &plainText, int fontSizeHalfPt, bool bold)
{
    int best = 0;
    const QStringList words = plainText.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    for (const QString &w : words) {
        if (w.size() <= 10) {
            best = qMax(best, estimateTextWidthTwips(w, fontSizeHalfPt, bold));
            continue;
        }
        // Long token (>10 chars): Word can break after '-', '/', '–', '_'
        int segStart = 0;
        bool hadBreak = false;
        for (int i = 0; i < w.size(); ++i) {
            const QChar c = w[i];
            if ((c == '-' || c == '/' || c == QChar(0x2013) || c == '_') && i > segStart && i + 1 < w.size()) {
                hadBreak = true;
                best = qMax(best, estimateTextWidthTwips(w.mid(segStart, i - segStart + 1), fontSizeHalfPt, bold));
                segStart = i + 1;
            }
        }
        if (hadBreak) {
            if (segStart < w.size()) {
                best = qMax(best, estimateTextWidthTwips(w.mid(segStart), fontSizeHalfPt, bold));
            }
        } else {
            best = qMax(best, estimateTextWidthTwips(w, fontSizeHalfPt, bold));
        }
    }
    return best;
}

// Longest single-line visual width of a cell (capped so giant multi-sentence paragraphs don't starve siblings)
static int maxLineWidthTwips(const QString &plainText, int fontSizeHalfPt, bool bold, int maxCharsCap = 110)
{
    int best = 0;
    const QStringList lines = plainText.split(QChar('\n'));
    for (const QString &ln : lines) {
        const QString t = ln.trimmed();
        if (t.isEmpty()) continue;
        best = qMax(best, estimateTextWidthTwips(t.size() > maxCharsCap ? t.left(maxCharsCap) : t, fontSizeHalfPt, bold));
    }
    return best;
}

// Enforces per-column minimum widths by borrowing proportionally from columns with surplus,
// then places any integer-rounding remainder on the widest column so sum(widths) == targetSum exactly.
static void enforceMinWidthsAndExactSum(QList<int> &widths, const QVector<int> &floors, int targetSum)
{
    const int n = widths.size();
    if (n <= 0 || targetSum <= 0) return;

    // Ensure floors themselves fit inside targetSum
    QVector<int> effFloors = floors;
    if (effFloors.size() != n) effFloors.fill(300, n);
    qint64 sumFloors = 0;
    for (int c = 0; c < n; ++c) sumFloors += effFloors[c];
    if (sumFloors > targetSum && sumFloors > 0) {
        const double scale = static_cast<double>(targetSum) / static_cast<double>(sumFloors);
        for (int c = 0; c < n; ++c) {
            effFloors[c] = qMax(180, static_cast<int>(std::floor(effFloors[c] * scale)));
        }
    }

    int deficit = 0;
    int totalSurplus = 0;
    for (int c = 0; c < n; ++c) {
        if (widths[c] < effFloors[c]) {
            deficit += (effFloors[c] - widths[c]);
            widths[c] = effFloors[c];
        } else {
            totalSurplus += (widths[c] - effFloors[c]);
        }
    }
    if (deficit > 0 && totalSurplus > 0) {
        int borrowed = 0;
        for (int c = 0; c < n; ++c) {
            const int surp = widths[c] - effFloors[c];
            if (surp <= 0) continue;
            const int take = qMin(surp, qRound(static_cast<double>(deficit) * surp / totalSurplus));
            widths[c] -= take;
            borrowed += take;
        }
        int remDeficit = deficit - borrowed;
        while (remDeficit > 0) {
            int bestCol = -1;
            int bestSurp = 0;
            for (int c = 0; c < n; ++c) {
                const int surp = widths[c] - effFloors[c];
                if (surp > bestSurp) { bestSurp = surp; bestCol = c; }
            }
            if (bestCol < 0) break;
            const int take = qMin(bestSurp, remDeficit);
            widths[bestCol] -= take;
            remDeficit -= take;
        }
    }

    // Exact sum adjustment on the widest column (never distorts a narrow last column like "Год" or "Статус")
    int used = 0;
    int widestCol = 0;
    for (int c = 0; c < n; ++c) {
        used += widths[c];
        if (widths[c] > widths[widestCol]) widestCol = c;
    }
    int delta = targetSum - used;
    if (delta != 0) {
        if (widths[widestCol] + delta >= effFloors[widestCol]) {
            widths[widestCol] += delta;
        } else {
            // Distribute negative delta across columns with surplus
            for (int c = 0; c < n && delta < 0; ++c) {
                const int surp = widths[c] - effFloors[c];
                if (surp > 0) {
                    const int take = qMin(surp, -delta);
                    widths[c] -= take;
                    delta += take;
                }
            }
            if (delta != 0) widths[widestCol] = qMax(180, widths[widestCol] + delta);
        }
    }
}

static QString renderTableXml(const QString &caption,
                              const QStringList &headers,
                              const QJsonArray &rows,
                              const QJsonArray &colWidthsPct,
                              int fontSizeHalfPt,
                              RenderContext &ctx,
                              const QJsonArray &headerRowsJson = QJsonArray(),
                              const QString &headerFill = QString(),
                              const QJsonObject &tableStyleOpts = QJsonObject())
{
    const QString cleanCaption = sanitizeDocText(caption);
    const QString effHeaderFill = normalizeHexColor(headerFill, true);

    // Normalize flat 1-row arrays (e.g. ["1", "Item", "10"] emitted by mid-tier LLMs or C++ brace init)
    QJsonArray effHeaderRows = headerRowsJson;
    if (!effHeaderRows.isEmpty() && !effHeaderRows.at(0).isArray() && !effHeaderRows.at(0).isObject()) {
        effHeaderRows = QJsonArray{QJsonValue(effHeaderRows)};
    }
    QJsonArray effRows = rows;
    if (!effRows.isEmpty() && !effRows.at(0).isArray() && !effRows.at(0).isObject()) {
        effRows = QJsonArray{QJsonValue(effRows)};
    }

    // Normalize all rows (header rows + data rows) into TableCellSpec grids
    QList<QPair<bool, QList<TableCellSpec>>> allRows;
    if (!effHeaderRows.isEmpty()) {
        for (const QJsonValue &hrv : effHeaderRows) {
            QList<TableCellSpec> specs;
            for (const QJsonValue &cv : hrv.toArray()) specs.append(parseTableCellSpec(cv));
            if (!specs.isEmpty()) allRows.append({true, specs});
        }
    } else if (!headers.isEmpty()) {
        QList<TableCellSpec> specs;
        for (const QString &h : headers) {
            TableCellSpec sc;
            sc.text = sanitizeDocText(h);
            specs.append(sc);
        }
        allRows.append({true, specs});
    }

    for (const QJsonValue &rv : effRows) {
        QList<TableCellSpec> specs;
        if (rv.isArray()) {
            for (const QJsonValue &cv : rv.toArray()) specs.append(parseTableCellSpec(cv));
        } else if (rv.isObject()) {
            const QJsonObject ro = rv.toObject();
            for (const QString &h : headers) specs.append(parseTableCellSpec(ro.value(h)));
        }
        allRows.append({false, specs});
    }

    // Compute exact logical column count accounting for colspan & rowspan carry-overs
    int colCount = headers.size();
    {
        QVector<int> carry;
        for (const auto &pr : allRows) {
            int c = 0;
            int idx = 0;
            while (idx < pr.second.size() || c < carry.size()) {
                if (c < carry.size() && carry[c] > 0) {
                    carry[c]--;
                    c++;
                    continue;
                }
                if (idx >= pr.second.size()) break;
                const TableCellSpec &cell = pr.second[idx++];
                const int cs = qMax(1, cell.colspan);
                const int rs = qMax(1, cell.rowspan);
                while (carry.size() < c + cs) carry.append(0);
                if (rs > 1) {
                    for (int k = 0; k < cs; ++k) carry[c + k] = qMax(carry[c + k], rs - 1);
                }
                c += cs;
            }
            colCount = qMax(colCount, c);
        }
    }
    if (colCount <= 0) return QString();

    const int totalTableTwips = ctx.currentGeom.contentW(ctx.includeGostFrame);

    // Measure font-aware column metrics across header + up to 200 data rows, respecting colspan/rowspan carry-overs!
    constexpr int kCellMarH = 170;   // tblCellMar left=85 + right=85 dxa
    constexpr int kCellPadSafety = 85;
    const double emTw = qMax(120.0, static_cast<double>(fontSizeHalfPt) * 10.0);
    const int maxTokenCapTw = qRound(7.2 * emTw); // ~1440 twips at 10pt: fits 11-12 char words, dates, years intact

    QVector<QString> colHeaderText(colCount);
    for (int c = 0; c < headers.size() && c < colCount; ++c) {
        colHeaderText[c] = sanitizeDocText(headers[c]).trimmed();
    }
    QVector<int> colMaxTokenTw(colCount, 0);
    QVector<int> colHeaderLineTw(colCount, 0);
    QVector<QVector<int>> colDataLineTw(colCount);
    QVector<int> colMaxDataLen(colCount, 0);
    QVector<bool> colAllShortNumeric(colCount, true);
    QVector<int> colNonEmptyDataCount(colCount, 0);

    static const QRegularExpression shortNumDateRe(
        QStringLiteral("^[\\d\\s.,/\u2013\u2014\\-\u2116%\u00B0\u00B1]+$"));

    {
        QVector<int> carry(colCount, 0);
        int dataSampled = 0;
        for (const auto &pr : allRows) {
            const bool isHdr = pr.first;
            if (!isHdr && dataSampled++ >= 200) break;
            int c = 0;
            int idx = 0;
            while (c < colCount) {
                if (carry[c] > 0) {
                    carry[c]--;
                    c++;
                    continue;
                }
                if (idx >= pr.second.size()) break;
                const TableCellSpec &cell = pr.second[idx++];
                int cs = qBound(1, cell.colspan, colCount - c);
                for (int k = 1; k < cs; ++k) {
                    if (carry[c + k] > 0) { cs = k; break; }
                }
                const int rs = qMax(1, cell.rowspan);
                if (rs > 1) {
                    for (int k = 0; k < cs && (c + k) < colCount; ++k) {
                        carry[c + k] = qMax(carry[c + k], rs - 1);
                    }
                }
                if (cs == 1) {
                    const QString plain = stripInlineMarkupForMetrics(cell.text).trimmed();
                    const bool cellBold = cell.hasBold ? cell.bold : isHdr;
                    if (!plain.isEmpty()) {
                        colMaxTokenTw[c] = qMax(colMaxTokenTw[c], maxUnbreakableTokenTwips(plain, fontSizeHalfPt, cellBold));
                        const int lineTw = maxLineWidthTwips(plain, fontSizeHalfPt, cellBold, 110);
                        if (isHdr) {
                            colHeaderText[c] = plain;
                            colHeaderLineTw[c] = qMax(colHeaderLineTw[c], lineTw);
                        } else {
                            colDataLineTw[c].append(lineTw);
                            colMaxDataLen[c] = qMax(colMaxDataLen[c], plain.size());
                            colNonEmptyDataCount[c]++;
                            if (plain.size() > 12 || !shortNumDateRe.match(plain).hasMatch()) {
                                colAllShortNumeric[c] = false;
                            }
                        }
                    }
                }
                c += cs;
            }
        }
    }

    // Phase 1: Per-column minimum widths so numbers/years/dates/short words never split mid-token
    const int hardFloor = qMin(560, qMax(260, totalTableTwips / qMax(1, colCount)));
    QVector<int> minTwips(colCount, hardFloor);
    for (int c = 0; c < colCount; ++c) {
        const int need = qMin(colMaxTokenTw[c], maxTokenCapTw) + kCellMarH + kCellPadSafety;
        minTwips[c] = qMax(hardFloor, need);
    }
    // Compress minTwips gently if sum exceeds 92% of totalTableTwips (e.g. dense 9-col portrait table)
    {
        qint64 sumMin = 0;
        for (int m : minTwips) sumMin += m;
        const int maxMinBudget = qRound(totalTableTwips * 0.92);
        if (sumMin > maxMinBudget) {
            const qint64 baseTotal = static_cast<qint64>(hardFloor) * colCount;
            if (baseTotal < maxMinBudget && sumMin > baseTotal) {
                const double scale = static_cast<double>(maxMinBudget - baseTotal) / static_cast<double>(sumMin - baseTotal);
                for (int c = 0; c < colCount; ++c) {
                    minTwips[c] = hardFloor + static_cast<int>(std::floor((minTwips[c] - hardFloor) * scale));
                }
            } else {
                const double scale = static_cast<double>(totalTableTwips) / static_cast<double>(sumMin);
                for (int c = 0; c < colCount; ++c) {
                    minTwips[c] = qMax(200, static_cast<int>(std::floor(minTwips[c] * scale)));
                }
            }
        }
    }

    // Gentle short-token floor for explicit col_widths_pct & canonical tables:
    // protects short tokens like "2026", "Год", "№ п/п", "Статус" without overriding deliberate narrow text columns
    const int shortTokenFloorCap = qRound(4.8 * emTw) + kCellMarH + kCellPadSafety;
    QVector<int> pctFloors(colCount, hardFloor);
    for (int c = 0; c < colCount; ++c) {
        pctFloors[c] = qMin(minTwips[c], shortTokenFloorCap);
    }

    QList<int> colTwips;

    // 1. Explicit percentages (protected against crushing short tokens like 4-digit years)
    if (colWidthsPct.size() == colCount) {
        double sum = 0.0;
        QList<double> raw;
        for (int c = 0; c < colCount; ++c) {
            const double w = qMax(1.0, colWidthsPct.at(c).toDouble(0.0));
            raw.append(w);
            sum += w;
        }
        if (sum > 0.0) {
            for (int c = 0; c < colCount; ++c) {
                colTwips.append(qMax(240, qRound(totalTableTwips * raw[c] / sum)));
            }
            enforceMinWidthsAndExactSum(colTwips, pctFloors, totalTableTwips);
        }
    }

    // 2. Canonical GOST 21.110 (9 cols) or GOST drawing list (3 cols) or two-phase water-filling auto-sizing
    if (colTwips.size() != colCount) {
        colTwips.clear();
        QList<double> canonicalWeights;
        if (colCount == 9 && colHeaderText.size() == 9 &&
            colHeaderText[0].contains(QStringLiteral("Поз"), Qt::CaseInsensitive)) {
            canonicalWeights = {5.0, 32.0, 18.0, 9.0, 10.0, 6.0, 5.0, 7.0, 8.0};
        } else if (colCount == 3 && colHeaderText.size() == 3 &&
                   colHeaderText[0].contains(QStringLiteral("Лист"), Qt::CaseInsensitive)) {
            canonicalWeights = {10.0, 68.0, 22.0};
        }

        if (!canonicalWeights.isEmpty()) {
            double sum = 0.0;
            for (double w : canonicalWeights) sum += w;
            for (int c = 0; c < colCount; ++c) {
                colTwips.append(qMax(260, qRound(totalTableTwips * canonicalWeights[c] / sum)));
            }
            enforceMinWidthsAndExactSum(colTwips, pctFloors, totalTableTwips);
        } else if (colCount == 1) {
            colTwips.append(totalTableTwips);
        } else {
            // Phase 2: Two-phase water-filling distribution using P90 data line widths + sublinear pow(need, 0.65)
            QVector<int> desiredTw(colCount, 0);
            for (int c = 0; c < colCount; ++c) {
                int p90Data = 0;
                if (!colDataLineTw[c].isEmpty()) {
                    QVector<int> sorted = colDataLineTw[c];
                    std::sort(sorted.begin(), sorted.end());
                    const int p90Idx = qBound(0, static_cast<int>(std::floor((sorted.size() - 1) * 0.90)), sorted.size() - 1);
                    p90Data = sorted[p90Idx];
                }
                const int contentLineTw = qMax(colHeaderLineTw[c], p90Data);
                desiredTw[c] = qMax(minTwips[c], contentLineTw + kCellMarH + kCellPadSafety);
            }

            QVector<double> alloc(colCount, 0.0);
            double used = 0.0;
            for (int c = 0; c < colCount; ++c) {
                alloc[c] = static_cast<double>(minTwips[c]);
                used += alloc[c];
            }
            double rem = qMax(0.0, static_cast<double>(totalTableTwips) - used);

            // Pass 2A: Iterative water-filling up to desiredTw[c] so short columns never waste space
            // while long descriptive columns receive the remaining page width smoothly
            for (int iter = 0; iter < colCount && rem > 1.0; ++iter) {
                QVector<double> weights(colCount, 0.0);
                double sumW = 0.0;
                for (int c = 0; c < colCount; ++c) {
                    const double need = static_cast<double>(desiredTw[c]) - alloc[c];
                    if (need > 0.5) {
                        weights[c] = std::pow(need, 0.65);
                        sumW += weights[c];
                    }
                }
                if (sumW <= 0.0) break;

                double spent = 0.0;
                bool cappedAny = false;
                for (int c = 0; c < colCount; ++c) {
                    if (weights[c] <= 0.0) continue;
                    const double need = static_cast<double>(desiredTw[c]) - alloc[c];
                    const double share = rem * (weights[c] / sumW);
                    if (share >= need) {
                        alloc[c] += need;
                        spent += need;
                        cappedAny = true;
                    } else {
                        alloc[c] += share;
                        spent += share;
                    }
                }
                rem = qMax(0.0, rem - spent);
                if (!cappedAny) break;
            }

            // Pass 2B: If every column already fits on 1 line, expand gracefully to fill totalTableTwips
            if (rem > 1.0) {
                double sumBase = 0.0;
                for (int c = 0; c < colCount; ++c) sumBase += qMax(1.0, alloc[c]);
                for (int c = 0; c < colCount; ++c) {
                    alloc[c] += rem * (qMax(1.0, alloc[c]) / sumBase);
                }
            }

            for (int c = 0; c < colCount; ++c) {
                colTwips.append(qMax(200, qRound(alloc[c])));
            }
            enforceMinWidthsAndExactSum(colTwips, minTwips, totalTableTwips);
        }
    }

    QList<bool> centerCol;
    for (int c = 0; c < colCount; ++c) {
        const QString h = colHeaderText[c].trimmed().toLower();
        const bool isClassicNarrow = (h == QStringLiteral("№") || h.startsWith(QStringLiteral("№ ")) ||
                                      h.startsWith(QStringLiteral("поз")) || h.startsWith(QStringLiteral("кол")) ||
                                      h.startsWith(QStringLiteral("ед.")) || h == QStringLiteral("лист") ||
                                      h.startsWith(QStringLiteral("масса")) || h == QStringLiteral("п/п"));
        const bool isShortTabularHeader =
            colMaxDataLen[c] <= 16 &&
            (h == QStringLiteral("год") || h.startsWith(QStringLiteral("год ")) ||
             h == QStringLiteral("дата") || h == QStringLiteral("срок") ||
             h == QStringLiteral("стадия") || h == QStringLiteral("формат") ||
             h == QStringLiteral("версия") || h == QStringLiteral("изм.") ||
             h == QStringLiteral("изм") || h == QStringLiteral("код"));
        const bool isAllShortNumDate =
            (colNonEmptyDataCount[c] > 0 && colAllShortNumeric[c] && colMaxDataLen[c] <= 12);
        centerCol.append(isClassicNarrow || isShortTabularHeader || isAllShortNumDate);
    }

    const QString tblFont = tableStyleOpts.contains(QStringLiteral("font_name"))
        ? tableStyleOpts.value(QStringLiteral("font_name")).toString().trimmed()
        : (tableStyleOpts.contains(QStringLiteral("font")) ? tableStyleOpts.value(QStringLiteral("font")).toString().trimmed() : QString());
    const QString effTblFont = tblFont.isEmpty() ? ctx.defaultFont : tblFont;
    const QString tblTextColor = normalizeHexColor(tableStyleOpts.value(QStringLiteral("color")).toString(), false);
    const QString effTblTextColor = tblTextColor.isEmpty() ? ctx.defaultColor : tblTextColor;
    const QString headerTextColor = normalizeHexColor(tableStyleOpts.value(QStringLiteral("header_text_color")).toString(), false);
    const QString stripeFill = normalizeHexColor(tableStyleOpts.value(QStringLiteral("stripe_fill")).toString(), true);
    const QString tblBorderStyle = tableStyleOpts.contains(QStringLiteral("border_style"))
        ? normalizeBorderStyle(tableStyleOpts.value(QStringLiteral("border_style")).toString(), QStringLiteral("single"))
        : (tableStyleOpts.value(QStringLiteral("borders")).isString()
               ? normalizeBorderStyle(tableStyleOpts.value(QStringLiteral("borders")).toString(), QStringLiteral("single"))
               : QStringLiteral("single"));
    const QString tblBorderColorRaw = normalizeHexColor(tableStyleOpts.value(QStringLiteral("border_color")).toString(), false);
    const QString tblBorderColor = (!tblBorderColorRaw.isEmpty() && tblBorderColorRaw != QStringLiteral("auto"))
        ? tblBorderColorRaw
        : QStringLiteral("000000");
    const int outerBorderSz = tableStyleOpts.contains(QStringLiteral("border_size_pt"))
        ? qBound(2, qRound(tableStyleOpts.value(QStringLiteral("border_size_pt")).toDouble(1.0) * 8.0), 48)
        : 8;
    const int innerBorderSz = qMax(2, outerBorderSz / 2);
    const QString tblAlignRaw = tableStyleOpts.value(QStringLiteral("align")).toString().trimmed();
    const QString tblJcXml = tblAlignRaw.isEmpty() ? QString() : QStringLiteral("<w:jc w:val=\"%1\"/>").arg(normAlign(tblAlignRaw));

    QString xml;
    if (!cleanCaption.isEmpty()) {
        ParagraphStyle capPs;
        capPs.align = QStringLiteral("left");
        capPs.spaceBefore = 120;
        capPs.spaceAfter = 60;
        capPs.keepNext = true;
        RunStyle capRs;
        capRs.fontName = effTblFont;
        capRs.halfPtSize = 24;
        capRs.color = effTblTextColor;
        xml += renderParagraphXml(renderRichRunsXml(cleanCaption, capRs, true, effTblFont), capPs);
    }

    auto borderEdgeXml = [&](const char *tag, int sz) -> QString {
        if (tblBorderStyle == QStringLiteral("none")) {
            return QStringLiteral("<w:%1 w:val=\"none\" w:sz=\"0\" w:space=\"0\" w:color=\"auto\"/>").arg(QLatin1String(tag));
        }
        return QStringLiteral("<w:%1 w:val=\"%2\" w:sz=\"%3\" w:space=\"0\" w:color=\"%4\"/>")
            .arg(QLatin1String(tag), tblBorderStyle).arg(sz).arg(tblBorderColor);
    };

    // Strict ECMA-376 CT_TblPr order: tblW -> jc -> tblBorders -> tblLayout -> tblCellMar
    xml += QStringLiteral("<w:tbl><w:tblPr><w:tblW w:w=\"%1\" w:type=\"dxa\"/>%2<w:tblBorders>").arg(totalTableTwips).arg(tblJcXml);
    xml += borderEdgeXml("top", outerBorderSz) + borderEdgeXml("left", outerBorderSz) +
           borderEdgeXml("bottom", outerBorderSz) + borderEdgeXml("right", outerBorderSz) +
           borderEdgeXml("insideH", innerBorderSz) + borderEdgeXml("insideV", innerBorderSz);
    xml += QStringLiteral(
        "</w:tblBorders>"
        "<w:tblLayout w:type=\"fixed\"/>"
        "<w:tblCellMar>"
        "<w:top w:w=\"60\" w:type=\"dxa\"/><w:left w:w=\"85\" w:type=\"dxa\"/>"
        "<w:bottom w:w=\"60\" w:type=\"dxa\"/><w:right w:w=\"85\" w:type=\"dxa\"/>"
        "</w:tblCellMar>"
        "</w:tblPr>\n<w:tblGrid>");
    for (int tw : colTwips) {
        xml += QStringLiteral("<w:gridCol w:w=\"%1\"/>").arg(tw);
    }
    xml += QStringLiteral("</w:tblGrid>\n");

    struct ActiveVMerge {
        int remaining = 0;
        int spanCols = 1;
        QString fill;
    };
    QVector<ActiveVMerge> vMerges(colCount);

    auto sumSpanTwips = [&](int startCol, int spanCols) {
        int s = 0;
        for (int k = 0; k < spanCols && (startCol + k) < colTwips.size(); ++k) s += colTwips[startCol + k];
        return qMax(200, s);
    };

    // Determine last header row so we can draw a crisp divider line below headers
    // and attach header rows to the first data row with <w:keepNext/>
    int lastHeaderRowIdx = -1;
    for (int r = 0; r < allRows.size(); ++r) {
        if (allRows[r].first) lastHeaderRowIdx = r;
    }
    const bool hasDataAfterHeader = (lastHeaderRowIdx >= 0 && lastHeaderRowIdx + 1 < allRows.size());
    const QString headerDividerBordersXml = (tblBorderStyle == QStringLiteral("none"))
        ? QString()
        : QStringLiteral("<w:tcBorders><w:bottom w:val=\"%1\" w:sz=\"%2\" w:space=\"0\" w:color=\"%3\"/></w:tcBorders>")
              .arg(tblBorderStyle).arg(outerBorderSz).arg(tblBorderColor);

    int dataRowCounter = 0;
    for (int rowIdx = 0; rowIdx < allRows.size(); ++rowIdx) {
        const auto &pr = allRows[rowIdx];
        const bool isHeader = pr.first;
        const bool isLastHeaderRow = (rowIdx == lastHeaderRowIdx && hasDataAfterHeader);
        const QList<TableCellSpec> &rowCells = pr.second;
        const bool isStripedRow = (!isHeader && !stripeFill.isEmpty() && (dataRowCounter % 2 == 1));
        if (!isHeader) {
            ctx.rowsWritten++;
            dataRowCounter++;
        }

        xml += QStringLiteral("<w:tr><w:trPr><w:cantSplit/>");
        if (isHeader) xml += QStringLiteral("<w:tblHeader/>");
        xml += QStringLiteral("</w:trPr>");

        int c = 0;
        int srcIdx = 0;
        while (c < colCount) {
            if (vMerges[c].remaining > 0) {
                const int span = qBound(1, vMerges[c].spanCols, colCount - c);
                const QString contFill = vMerges[c].fill;
                const bool emitHdrBottom = (isLastHeaderRow && vMerges[c].remaining == 1 && !headerDividerBordersXml.isEmpty());
                // Strict ECMA-376 CT_TcPr order: tcW -> gridSpan -> vMerge -> tcBorders -> shd -> vAlign
                xml += QStringLiteral("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/>").arg(sumSpanTwips(c, span));
                if (span > 1) xml += QStringLiteral("<w:gridSpan w:val=\"%1\"/>").arg(span);
                xml += QStringLiteral("<w:vMerge/>");
                if (emitHdrBottom) xml += headerDividerBordersXml;
                if (!contFill.isEmpty()) xml += QStringLiteral("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"%1\"/>").arg(xmlEsc(contFill));
                xml += QStringLiteral("<w:vAlign w:val=\"center\"/></w:tcPr><w:p>");
                if (isHeader && hasDataAfterHeader) xml += QStringLiteral("<w:pPr><w:keepNext/></w:pPr>");
                xml += QStringLiteral("</w:p></w:tc>");
                for (int k = 0; k < span && (c + k) < colCount; ++k) vMerges[c + k].remaining--;
                c += span;
                continue;
            }

            TableCellSpec cell;
            if (srcIdx < rowCells.size()) cell = rowCells[srcIdx++];
            int spanCols = qBound(1, cell.colspan, colCount - c);
            // Don't cross into an active vMerge column
            for (int k = 1; k < spanCols; ++k) {
                if (vMerges[c + k].remaining > 0) { spanCols = k; break; }
            }
            const int spanRows = qMax(1, cell.rowspan);
            const QString fill = !cell.fill.isEmpty()
                ? cell.fill
                : (isHeader ? effHeaderFill : (isStripedRow ? stripeFill : QString()));
            const bool cellBold = cell.hasBold ? cell.bold : isHeader;
            const bool cellItalic = cell.hasItalic ? cell.italic : false;
            const QString cellAlign = !cell.align.isEmpty()
                ? normAlign(cell.align)
                : (isHeader ? QStringLiteral("center") : (centerCol[c] ? QStringLiteral("center") : QStringLiteral("left")));
            const QString cellVAlign = cell.vAlign.isEmpty() ? QStringLiteral("center") : cell.vAlign;
            const bool emitHdrBottom = (isLastHeaderRow && spanRows == 1 && !headerDividerBordersXml.isEmpty());

            if (spanRows > 1) {
                for (int k = 0; k < spanCols && (c + k) < colCount; ++k) {
                    vMerges[c + k].remaining = spanRows - 1;
                    vMerges[c + k].spanCols = spanCols;
                    vMerges[c + k].fill = fill;
                }
            }

            // Strict ECMA-376 CT_TcPr order: tcW -> gridSpan -> vMerge -> tcBorders -> shd -> vAlign
            xml += QStringLiteral("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/>").arg(sumSpanTwips(c, spanCols));
            if (spanCols > 1) xml += QStringLiteral("<w:gridSpan w:val=\"%1\"/>").arg(spanCols);
            if (spanRows > 1) xml += QStringLiteral("<w:vMerge w:val=\"restart\"/>");
            if (emitHdrBottom) xml += headerDividerBordersXml;
            if (!fill.isEmpty()) xml += QStringLiteral("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"%1\"/>").arg(xmlEsc(fill));
            xml += QStringLiteral("<w:vAlign w:val=\"%1\"/></w:tcPr>").arg(cellVAlign);

            RunStyle cellRs;
            cellRs.fontName = cell.fontName.isEmpty() ? effTblFont : cell.fontName;
            cellRs.halfPtSize = cell.halfPtSize > 0 ? cell.halfPtSize : fontSizeHalfPt;
            cellRs.bold = cellBold;
            cellRs.hasBold = cell.hasBold;
            cellRs.italic = cellItalic;
            cellRs.hasItalic = cell.hasItalic;
            cellRs.strike = cell.strike;
            cellRs.hasStrike = cell.hasStrike;
            cellRs.underline = cell.underline;
            cellRs.color = !cell.color.isEmpty()
                ? cell.color
                : (isHeader && !headerTextColor.isEmpty() ? headerTextColor : effTblTextColor);
            cellRs.highlight = cell.highlight;
            cellRs.shading = cell.textShading;

            if (!cell.runs.isEmpty()) {
                xml += QStringLiteral("<w:p><w:pPr>");
                if (isHeader && hasDataAfterHeader) xml += QStringLiteral("<w:keepNext/>");
                xml += QStringLiteral("<w:spacing w:before=\"20\" w:after=\"20\" w:line=\"240\" w:lineRule=\"auto\"/>"
                                      "<w:jc w:val=\"%1\"/></w:pPr>").arg(cellAlign);
                xml += renderRunsArrayXml(cell.runs, cellRs, ctx);
                xml += QStringLiteral("</w:p>");
            } else {
                const QStringList lines = cell.text.split(QChar('\n'));
                for (const QString &ln : lines) {
                    // Strict ECMA-376 CT_PPr order: keepNext -> spacing -> jc
                    xml += QStringLiteral("<w:p><w:pPr>");
                    if (isHeader && hasDataAfterHeader) xml += QStringLiteral("<w:keepNext/>");
                    xml += QStringLiteral("<w:spacing w:before=\"20\" w:after=\"20\" w:line=\"240\" w:lineRule=\"auto\"/>"
                                          "<w:jc w:val=\"%1\"/></w:pPr>").arg(cellAlign);
                    xml += renderRichRunsXml(ln, cellRs, true, effTblFont);
                    xml += QStringLiteral("</w:p>");
                }
            }
            xml += QStringLiteral("</w:tc>");
            c += spanCols;
        }
        xml += QStringLiteral("</w:tr>\n");
    }

    xml += QStringLiteral("</w:tbl>\n");
    xml += QStringLiteral("<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"80\" w:line=\"120\" w:lineRule=\"exact\"/></w:pPr></w:p>\n");
    ctx.tablesRendered++;
    return xml;
}

static QString renderTocBlockXml(const QJsonObject &block, const RenderContext &ctx)
{
    const QString title = block.value("title").toString(QStringLiteral("СОДЕРЖАНИЕ")).trimmed();
    const int maxLevel = qBound(1, block.value("max_level").toInt(3), 3);
    QString xml;
    if (!title.isEmpty()) {
        // Rendered without Heading style so TOC does not list itself
        xml += renderSingleParagraphXml(title, true, false, 28, QStringLiteral("center"), 0, 140, 0, 0, 0, true);
    }

    // Genuine OOXML TOC field (updates page numbers automatically in MS Word / convert_to_pdf)
    xml += QStringLiteral(
        "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"60\" w:line=\"276\" w:lineRule=\"auto\"/></w:pPr>"
        "<w:r><w:fldChar w:fldCharType=\"begin\" w:dirty=\"true\"/></w:r>"
        "<w:r><w:instrText xml:space=\"preserve\"> TOC \\o \"1-%1\" \\h \\z \\u </w:instrText></w:r>"
        "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>").arg(maxLevel);

    bool firstEntry = true;
    for (const TocEntry &te : ctx.tocHeadings) {
        if (te.level > maxLevel || te.text.trimmed().isEmpty()) continue;
        if (!firstEntry) {
            const int leftInd = (te.level - 1) * 340;
            xml += QStringLiteral("</w:p>\n<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"50\" w:line=\"260\" w:lineRule=\"auto\"/>");
            if (leftInd > 0) xml += QStringLiteral("<w:ind w:left=\"%1\"/>").arg(leftInd);
            xml += QStringLiteral("</w:pPr>");
        }
        xml += makeStyledRunXml(te.text, te.level == 1, false, false, 24);
        firstEntry = false;
    }
    if (firstEntry) {
        xml += makeStyledRunXml(QStringLiteral("(Содержание обновится автоматически при экспорте в PDF или F9 в Word)"), false, true, false, 20);
    }
    xml += QStringLiteral("<w:r><w:fldChar w:fldCharType=\"end\"/></w:r></w:p>\n");
    return xml;
}

static QString renderBlockXml(const QJsonObject &block, RenderContext &ctx)
{
    QString type = block.value("type").toString().trimmed().toLower();
    if (type.isEmpty()) type = block.value("kind").toString().trimmed().toLower();
    ctx.blocksRendered++;

    if (type == QStringLiteral("page_break") || type == QStringLiteral("pagebreak") || type == QStringLiteral("break")) {
        ctx.pagesRendered++;
        return renderPageBreakXml();
    }

    if (type == QStringLiteral("toc") || type == QStringLiteral("table_of_contents")) {
        return renderTocBlockXml(block, ctx);
    }

    // Helper to build universal ParagraphStyle + RunStyle from a block JSON object
    auto buildParaStyleFromBlock = [](const QJsonObject &blk, const QString &defaultAlign, int defaultBefore, int defaultAfter,
                                      int defaultLineSpacing, int defaultFirstLineDxa, int defaultLeftDxa, int defaultHangingDxa,
                                      bool defaultKeepNext, const QString &styleId) -> ParagraphStyle {
        ParagraphStyle ps;
        ps.styleId = blk.value(QStringLiteral("style")).toString(styleId).trimmed();
        ps.align = normAlign(blk.value(QStringLiteral("align")).toString(), defaultAlign);
        ps.spaceBefore = blk.contains(QStringLiteral("space_before_pt"))
            ? qMax(0, ptToTwips(blk.value(QStringLiteral("space_before_pt")).toDouble(0.0)))
            : defaultBefore;
        ps.spaceAfter = blk.contains(QStringLiteral("space_after_pt"))
            ? qMax(0, ptToTwips(blk.value(QStringLiteral("space_after_pt")).toDouble(5.0)))
            : defaultAfter;
        ps.lineSpacing = blk.contains(QStringLiteral("line_spacing"))
            ? qBound(160, qRound(blk.value(QStringLiteral("line_spacing")).toDouble(1.15) * 240.0), 720)
            : defaultLineSpacing;
        if (blk.contains(QStringLiteral("indent_first_line_mm"))) {
            ps.firstLineIndentDxa = qMax(0, mmToTwips(blk.value(QStringLiteral("indent_first_line_mm")).toDouble(0.0)));
        } else if (blk.contains(QStringLiteral("indent_first_line"))) {
            ps.firstLineIndentDxa = blk.value(QStringLiteral("indent_first_line")).toBool(defaultFirstLineDxa > 0) ? 709 : 0;
        } else {
            ps.firstLineIndentDxa = defaultFirstLineDxa;
        }
        ps.leftIndentDxa = blk.contains(QStringLiteral("indent_left_mm"))
            ? qMax(0, mmToTwips(blk.value(QStringLiteral("indent_left_mm")).toDouble(0.0)))
            : defaultLeftDxa;
        ps.rightIndentDxa = blk.contains(QStringLiteral("indent_right_mm"))
            ? qMax(0, mmToTwips(blk.value(QStringLiteral("indent_right_mm")).toDouble(0.0)))
            : 0;
        ps.hangingDxa = blk.contains(QStringLiteral("hanging_indent_mm"))
            ? qMax(0, mmToTwips(blk.value(QStringLiteral("hanging_indent_mm")).toDouble(0.0)))
            : defaultHangingDxa;
        ps.keepNext = blk.contains(QStringLiteral("keep_next"))
            ? blk.value(QStringLiteral("keep_next")).toBool(defaultKeepNext)
            : defaultKeepNext;
        ps.keepLines = blk.value(QStringLiteral("keep_lines")).toBool(false);
        ps.pageBreakBefore = blk.value(QStringLiteral("page_break_before")).toBool(false);
        const QString rawShd = blk.contains(QStringLiteral("shading"))
            ? blk.value(QStringLiteral("shading")).toString()
            : blk.value(QStringLiteral("fill")).toString();
        if (!rawShd.trimmed().isEmpty()) {
            const QString hx = normalizeHexColor(rawShd, false);
            if (!hx.isEmpty() && hx != QStringLiteral("auto")) ps.shading = hx;
        }
        if (blk.contains(QStringLiteral("border"))) {
            ps.bordersXml = renderParagraphBordersXml(blk.value(QStringLiteral("border")));
        }
        return ps;
    };

    auto makeBaseRunStyle = [&](const QJsonObject &blk, int defaultHalfPt, bool defaultBold, bool defaultItalic, const QString &defaultColor) -> RunStyle {
        RunStyle rs;
        rs.fontName = ctx.defaultFont;
        rs.halfPtSize = defaultHalfPt;
        rs.bold = defaultBold;
        rs.italic = defaultItalic;
        rs.color = defaultColor;
        return parseRunStyleFromObject(blk, rs);
    };

    if (type == QStringLiteral("divider") || type == QStringLiteral("hr") || type == QStringLiteral("rule")) {
        const QString c = normalizeHexColor(block.value(QStringLiteral("color")).toString(), false);
        const QString col = (!c.isEmpty() && c != QStringLiteral("auto")) ? c : QStringLiteral("BFBFBF");
        const int sz = block.contains(QStringLiteral("size_pt"))
            ? qBound(2, qRound(block.value(QStringLiteral("size_pt")).toDouble(1.0) * 8.0), 48)
            : 8;
        const QString style = normalizeBorderStyle(block.value(QStringLiteral("border_style")).toString(), QStringLiteral("single"));
        ParagraphStyle ps;
        ps.spaceBefore = block.contains(QStringLiteral("space_before_pt")) ? qMax(0, ptToTwips(block.value(QStringLiteral("space_before_pt")).toDouble(4.0))) : 80;
        ps.spaceAfter = block.contains(QStringLiteral("space_after_pt")) ? qMax(0, ptToTwips(block.value(QStringLiteral("space_after_pt")).toDouble(4.0))) : 80;
        ps.lineSpacing = 120;
        ps.bordersXml = QStringLiteral("<w:pBdr><w:bottom w:val=\"%1\" w:sz=\"%2\" w:space=\"1\" w:color=\"%3\"/></w:pBdr>")
            .arg(style).arg(sz).arg(col);
        return renderParagraphXml(QString(), ps);
    }

    if (type == QStringLiteral("callout") || type == QStringLiteral("quote") || type == QStringLiteral("box")) {
        const bool isQuote = (type == QStringLiteral("quote"));
        const QString defaultFill = isQuote ? QStringLiteral("F7F7F7") : QStringLiteral("F2F6FC");
        const QString defaultBorderColor = isQuote ? QStringLiteral("A6A6A6") : QStringLiteral("2B579A");
        QJsonObject eff = block;
        if (!eff.contains(QStringLiteral("shading")) && !eff.contains(QStringLiteral("fill"))) {
            eff.insert(QStringLiteral("shading"), defaultFill);
        }
        if (!eff.contains(QStringLiteral("border"))) {
            eff.insert(QStringLiteral("border"), QJsonObject{
                {QStringLiteral("style"), QStringLiteral("single")},
                {QStringLiteral("color"), block.value(QStringLiteral("border_color")).toString(defaultBorderColor)},
                {QStringLiteral("size_pt"), block.contains(QStringLiteral("border_size_pt")) ? block.value(QStringLiteral("border_size_pt")).toDouble(3.0) : 3.0},
                {QStringLiteral("sides"), (type == QStringLiteral("box")) ? QStringLiteral("box") : QStringLiteral("left")},
                {QStringLiteral("space_pt"), 8.0}
            });
        }
        ParagraphStyle ps = buildParaStyleFromBlock(eff, QStringLiteral("both"), 80, 100, 260, 0, 280, 0, false,
                                                    isQuote ? QStringLiteral("Quote") : QString());
        ps.rightIndentDxa = qMax(ps.rightIndentDxa, 180);
        RunStyle baseRs = makeBaseRunStyle(block, ctx.defaultHalfPt, false, isQuote, ctx.defaultColor);
        const QString title = block.value(QStringLiteral("title")).toString().trimmed();
        const QString text = block.value(QStringLiteral("text")).toString();
        const QJsonArray runsArr = block.value(QStringLiteral("runs")).toArray();
        QString out;
        if (!title.isEmpty()) {
            ParagraphStyle tPs = ps;
            tPs.spaceAfter = 40;
            tPs.keepNext = true;
            RunStyle tRs = baseRs;
            tRs.bold = true;
            tRs.italic = false;
            if (block.contains(QStringLiteral("border_color")) || !isQuote) {
                const QString tc = normalizeHexColor(block.value(QStringLiteral("border_color")).toString(defaultBorderColor), false);
                if (!tc.isEmpty() && !block.contains(QStringLiteral("color"))) tRs.color = tc;
            }
            out += renderParagraphXml(renderRichRunsXml(sanitizeDocText(title), tRs, true, ctx.defaultFont), tPs);
            ps.spaceBefore = 0;
        }
        if (!runsArr.isEmpty()) {
            out += renderParagraphXml(renderRunsArrayXml(runsArr, baseRs, ctx), ps);
        } else if (!text.trimmed().isEmpty()) {
            const QStringList lines = sanitizeDocText(text).split(QLatin1Char('\n'));
            for (int li = 0; li < lines.size(); ++li) {
                ParagraphStyle lPs = ps;
                if (li > 0) lPs.spaceBefore = 0;
                if (li < lines.size() - 1) lPs.spaceAfter = 40;
                out += renderParagraphXml(renderRichRunsXml(lines[li], baseRs, block.value(QStringLiteral("parse_inline")).toBool(true), ctx.defaultFont), lPs);
            }
        }
        return out;
    }

    if (type == QStringLiteral("heading") || type == QStringLiteral("title") || type == QStringLiteral("header")) {
        const QString text = block.value("text").toString().trimmed();
        const QJsonArray runsArr = block.value(QStringLiteral("runs")).toArray();
        if (text.isEmpty() && runsArr.isEmpty()) return QString();
        const int level = qBound(1, block.value("level").toInt(1), 6);
        const int defaultHalfPt = (level == 1) ? 28 : (level == 2 ? 26 : (level == 3 ? 24 : 22));
        const QString defaultAlign = (level == 1 && ctx.includeGostFrame) ? QStringLiteral("center") : QStringLiteral("left");
        const int before = (level == 1) ? 140 : 120;
        const int after = (level == 1) ? 140 : 100;
        const QString styleId = QStringLiteral("Heading%1").arg(level);
        ParagraphStyle ps = buildParaStyleFromBlock(block, defaultAlign, before, after, 276, 0, 0, 0, true, styleId);
        const QString hColor = !ctx.headingColor.isEmpty() ? ctx.headingColor : ctx.defaultColor;
        RunStyle rs = makeBaseRunStyle(block, defaultHalfPt, true, false, hColor);
        const QString inner = !runsArr.isEmpty()
            ? renderRunsArrayXml(runsArr, rs, ctx)
            : renderRichRunsXml(sanitizeDocText(text), rs, block.value(QStringLiteral("parse_inline")).toBool(true), ctx.defaultFont);
        return renderParagraphXml(inner, ps);
    }

    if (type == QStringLiteral("paragraph") || type == QStringLiteral("text") || type == QStringLiteral("p")) {
        const QString text = block.value("text").toString();
        const QJsonArray runsArr = block.value(QStringLiteral("runs")).toArray();
        if (text.trimmed().isEmpty() && runsArr.isEmpty()) return QString();
        const QString defaultAlign = ctx.includeGostFrame ? QStringLiteral("both") : QStringLiteral("left");
        const QString align = normAlign(block.value("align").toString(), defaultAlign);
        const bool bold = block.value("bold").toBool(false);
        const bool parseInline = block.value("parse_inline").toBool(true);
        const bool defaultIndent = ctx.includeGostFrame && (align == QStringLiteral("both") || align == QStringLiteral("left")) && !bold;
        ParagraphStyle ps = buildParaStyleFromBlock(block, defaultAlign, 0, 100, 276, defaultIndent ? 709 : 0, 0, 0, false, QString());
        RunStyle rs = makeBaseRunStyle(block, ctx.defaultHalfPt, bold, block.value("italic").toBool(false), ctx.defaultColor);
        if (!runsArr.isEmpty()) {
            return renderParagraphXml(renderRunsArrayXml(runsArr, rs, ctx), ps);
        }
        const QStringList lines = sanitizeDocText(text).split(QLatin1Char('\n'));
        QString out;
        for (int li = 0; li < lines.size(); ++li) {
            const QString ln = lines[li].trimmed();
            if (ln.isEmpty() && lines.size() > 1) continue;
            ParagraphStyle lPs = ps;
            if (li > 0) lPs.spaceBefore = 0;
            out += renderParagraphXml(renderRichRunsXml(ln, rs, parseInline, ctx.defaultFont), lPs);
        }
        return out;
    }

    if (type == QStringLiteral("bullet_list") || type == QStringLiteral("bullets") ||
        type == QStringLiteral("list") || type == QStringLiteral("ul")) {
        const QJsonArray items = block.value("items").toArray();
        const QString bulletChar = block.value(QStringLiteral("bullet_char")).toString(
            ctx.includeGostFrame ? QStringLiteral("–") : QStringLiteral("•")).trimmed();
        const bool parseInline = block.value(QStringLiteral("parse_inline")).toBool(true);
        RunStyle baseRs = makeBaseRunStyle(block, ctx.defaultHalfPt, false, false, ctx.defaultColor);
        QString out;
        for (int i = 0; i < items.size(); ++i) {
            const QJsonValue iv = items.at(i);
            int level = 0;
            QString itemTxt;
            QJsonArray itemRuns;
            RunStyle itemRs = baseRs;
            if (iv.isObject()) {
                const QJsonObject io = iv.toObject();
                level = qBound(0, io.value(QStringLiteral("level")).toInt(0), 4);
                itemTxt = io.value(QStringLiteral("text")).toVariant().toString().trimmed();
                if (io.value(QStringLiteral("runs")).isArray()) itemRuns = io.value(QStringLiteral("runs")).toArray();
                itemRs = parseRunStyleFromObject(io, baseRs);
            } else {
                itemTxt = iv.toVariant().toString().trimmed();
            }
            if (itemTxt.isEmpty() && itemRuns.isEmpty()) continue;
            const int leftInd = 709 + level * 420;
            ParagraphStyle ps = buildParaStyleFromBlock(block, QStringLiteral("both"), 0, i == items.size() - 1 ? 100 : 50,
                                                        276, 0, leftInd, 260, false, QString());
            QString inner;
            if (!itemRuns.isEmpty()) {
                inner = makeStyledRunXml(bulletChar + QStringLiteral(" "), itemRs, ctx.defaultFont) +
                        renderRunsArrayXml(itemRuns, itemRs, ctx);
            } else {
                const QString prefix = itemTxt.startsWith(QStringLiteral("–")) || itemTxt.startsWith(QStringLiteral("- ")) ||
                                       itemTxt.startsWith(QStringLiteral("•"))
                    ? itemTxt
                    : (bulletChar + QStringLiteral(" ") + itemTxt);
                inner = renderRichRunsXml(sanitizeDocText(prefix), itemRs, parseInline, ctx.defaultFont);
            }
            out += renderParagraphXml(inner, ps);
        }
        return out;
    }

    if (type == QStringLiteral("numbered_list") || type == QStringLiteral("ordered_list") || type == QStringLiteral("ol")) {
        const QJsonArray items = block.value("items").toArray();
        const int startNum = qMax(1, block.value("start").toInt(1));
        const bool parseInline = block.value(QStringLiteral("parse_inline")).toBool(true);
        RunStyle baseRs = makeBaseRunStyle(block, ctx.defaultHalfPt, false, false, ctx.defaultColor);
        QString out;
        int counter = startNum;
        for (int i = 0; i < items.size(); ++i) {
            const QJsonValue iv = items.at(i);
            int level = 0;
            QString itemTxt;
            QJsonArray itemRuns;
            RunStyle itemRs = baseRs;
            if (iv.isObject()) {
                const QJsonObject io = iv.toObject();
                level = qBound(0, io.value(QStringLiteral("level")).toInt(0), 4);
                itemTxt = io.value(QStringLiteral("text")).toVariant().toString().trimmed();
                if (io.value(QStringLiteral("runs")).isArray()) itemRuns = io.value(QStringLiteral("runs")).toArray();
                itemRs = parseRunStyleFromObject(io, baseRs);
            } else {
                itemTxt = iv.toVariant().toString().trimmed();
            }
            if (itemTxt.isEmpty() && itemRuns.isEmpty()) continue;
            const int leftInd = 709 + level * 420;
            ParagraphStyle ps = buildParaStyleFromBlock(block, QStringLiteral("both"), 0, i == items.size() - 1 ? 100 : 50,
                                                        276, 0, leftInd, 320, false, QString());
            const QString numPrefix = QStringLiteral("%1. ").arg(counter++);
            QString inner;
            if (!itemRuns.isEmpty()) {
                inner = makeStyledRunXml(numPrefix, itemRs, ctx.defaultFont) +
                        renderRunsArrayXml(itemRuns, itemRs, ctx);
            } else {
                inner = renderRichRunsXml(sanitizeDocText(numPrefix + itemTxt), itemRs, parseInline, ctx.defaultFont);
            }
            out += renderParagraphXml(inner, ps);
        }
        return out;
    }

    if (type == QStringLiteral("table")) {
        QStringList hdrs;
        for (const QJsonValue &hv : block.value("headers").toArray()) {
            hdrs.append(hv.toVariant().toString());
        }
        const int halfPt = qBound(14, qRound(block.value("font_size_pt").toDouble(10.0) * 2.0), 28);
        const QString tblHeaderFill = block.contains("header_fill")
            ? block.value("header_fill").toString()
            : ctx.defaultHeaderFill;
        return renderTableXml(block.value("caption").toString().trimmed(),
                              hdrs,
                              block.value("rows").toArray(),
                              block.value("col_widths_pct").toArray(),
                              halfPt, ctx,
                              block.value("header_rows").toArray(),
                              tblHeaderFill,
                              block);
    }

    if (type == QStringLiteral("image") || type == QStringLiteral("picture") ||
        type == QStringLiteral("figure") || type == QStringLiteral("img")) {
        return renderImageBlockXml(block, ctx);
    }

    // Fallback: if LLM omitted `type`, infer from keys
    if (block.contains("headers") || block.contains("header_rows") || block.contains("rows")) {
        QJsonObject copy = block;
        copy.insert("type", QStringLiteral("table"));
        return renderBlockXml(copy, ctx);
    }
    if (block.contains("file_path") || block.contains("image_plot_id")) {
        QJsonObject copy = block;
        copy.insert("type", QStringLiteral("image"));
        return renderBlockXml(copy, ctx);
    }
    if (block.contains("items") && block.value("items").isArray()) {
        QJsonObject copy = block;
        copy.insert("type", QStringLiteral("bullet_list"));
        return renderBlockXml(copy, ctx);
    }
    if (block.contains("text") || block.contains(QStringLiteral("runs"))) {
        QJsonObject copy = block;
        copy.insert("type", QStringLiteral("paragraph"));
        return renderBlockXml(copy, ctx);
    }
    return QString();
}

static QString renderPageObjectXml(const QJsonObject &pageObj, RenderContext &ctx)
{
    QString xml;

    // Optional page heading / subtitle shorthands
    const QString heading = pageObj.value("heading").toString().trimmed();
    if (!heading.isEmpty()) {
        QJsonObject hBlk{
            {"type", QStringLiteral("heading")},
            {"text", heading},
            {"level", pageObj.value("heading_level").toInt(1)}
        };
        if (pageObj.contains("heading_align")) hBlk.insert("align", pageObj.value("heading_align"));
        xml += renderBlockXml(hBlk, ctx);
    }
    const QString subtitle = pageObj.value("subtitle").toString().trimmed();
    if (!subtitle.isEmpty()) {
        xml += renderSingleParagraphXml(subtitle, false, true, 22, QStringLiteral("center"), 0, 120);
        ctx.blocksRendered++;
    }

    // Ordered typed blocks array (most flexible form)
    if (pageObj.value("blocks").isArray()) {
        for (const QJsonValue &bv : pageObj.value("blocks").toArray()) {
            if (bv.isObject()) {
                xml += renderBlockXml(bv.toObject(), ctx);
            } else if (bv.isString() && !bv.toString().trimmed().isEmpty()) {
                xml += renderBlockXml(QJsonObject{{"type", QStringLiteral("paragraph")}, {"text", bv.toString()}}, ctx);
            }
        }
    }

    // Shorthand fields on a page object
    if (pageObj.contains("text") && pageObj.value("text").isString() && !pageObj.value("text").toString().trimmed().isEmpty()) {
        xml += renderBlockXml(QJsonObject{{"type", QStringLiteral("paragraph")}, {"text", pageObj.value("text").toString()}}, ctx);
    }
    if (pageObj.value("paragraphs").isArray()) {
        for (const QJsonValue &pv : pageObj.value("paragraphs").toArray()) {
            if (pv.isObject()) {
                QJsonObject po = pv.toObject();
                if (!po.contains("type")) po.insert("type", QStringLiteral("paragraph"));
                xml += renderBlockXml(po, ctx);
            } else if (!pv.toVariant().toString().trimmed().isEmpty()) {
                xml += renderBlockXml(QJsonObject{{"type", QStringLiteral("paragraph")}, {"text", pv.toVariant().toString()}}, ctx);
            }
        }
    }
    if (pageObj.value("bullets").isArray() || pageObj.value("items").isArray()) {
        const QJsonArray arr = pageObj.value("bullets").isArray() ? pageObj.value("bullets").toArray() : pageObj.value("items").toArray();
        if (!arr.isEmpty()) {
            xml += renderBlockXml(QJsonObject{{"type", QStringLiteral("bullet_list")}, {"items", arr}}, ctx);
        }
    }
    if (pageObj.value("numbered_list").isArray() && !pageObj.value("numbered_list").toArray().isEmpty()) {
        xml += renderBlockXml(QJsonObject{{"type", QStringLiteral("numbered_list")}, {"items", pageObj.value("numbered_list").toArray()}}, ctx);
    }
    if (pageObj.value("table").isObject()) {
        QJsonObject tb = pageObj.value("table").toObject();
        tb.insert("type", QStringLiteral("table"));
        xml += renderBlockXml(tb, ctx);
    }
    if (pageObj.value("tables").isArray()) {
        for (const QJsonValue &tv : pageObj.value("tables").toArray()) {
            if (tv.isObject()) {
                QJsonObject tb = tv.toObject();
                tb.insert("type", QStringLiteral("table"));
                xml += renderBlockXml(tb, ctx);
            }
        }
    }
    if (pageObj.value("image").isObject()) {
        QJsonObject ib = pageObj.value("image").toObject();
        ib.insert("type", QStringLiteral("image"));
        xml += renderBlockXml(ib, ctx);
    }
    if (pageObj.value("images").isArray()) {
        for (const QJsonValue &iv : pageObj.value("images").toArray()) {
            if (iv.isObject()) {
                QJsonObject ib = iv.toObject();
                ib.insert("type", QStringLiteral("image"));
                xml += renderBlockXml(ib, ctx);
            }
        }
    }
    return xml;
}

static void collectHeadingsForToc(const QJsonArray &pages, const QJsonArray &blocks, QList<TocEntry> &out)
{
    auto scanBlocks = [&](const QJsonArray &arr) {
        for (const QJsonValue &bv : arr) {
            if (!bv.isObject()) continue;
            const QJsonObject bo = bv.toObject();
            const QString t = bo.value("type").toString().trimmed().toLower();
            if (t == QStringLiteral("heading") || t == QStringLiteral("title") || t == QStringLiteral("header")) {
                const QString txt = bo.value("text").toString().trimmed();
                if (!txt.isEmpty()) out.append({qBound(1, bo.value("level").toInt(1), 3), txt});
            }
        }
    };
    for (const QJsonValue &pv : pages) {
        if (!pv.isObject()) continue;
        const QJsonObject po = pv.toObject();
        const QString h = po.value("heading").toString().trimmed();
        if (!h.isEmpty()) out.append({qBound(1, po.value("heading_level").toInt(1), 3), h});
        if (po.value("blocks").isArray()) scanBlocks(po.value("blocks").toArray());
    }
    scanBlocks(blocks);
}

static PageGeom resolvePageGeom(const QJsonObject &obj, const PageGeom &fallback)
{
    PageGeom g = fallback;
    const QString ps = obj.value("paper_size").toString().trimmed().toUpper();
    if (ps == QStringLiteral("A3") || ps == QStringLiteral("A4") || ps == QStringLiteral("A5")) {
        g.paperSize = ps;
    } else if (ps == QStringLiteral("LETTER")) {
        g.paperSize = QStringLiteral("Letter");
    } else if (ps == QStringLiteral("LEGAL")) {
        g.paperSize = QStringLiteral("Legal");
    }
    const QString ori = obj.value("orientation").toString().trimmed().toLower();
    if (ori == QStringLiteral("landscape") || ori == QStringLiteral("album")) g.landscape = true;
    else if (ori == QStringLiteral("portrait") || ori == QStringLiteral("book")) g.landscape = false;
    applyCustomMarginsAndCols(obj, g);
    return g;
}

static QString buildSectPrForGeom(const PageGeom &geom, bool includeGostFrame,
                                  const QString &rIdFtrFirst, const QString &rIdFtrDefault,
                                  bool nextPageSection = false,
                                  const QString &rIdHdrDefault = QString());

static QString renderPagesOrBlocksXml(const QJsonArray &pages, const QJsonArray &blocks,
                                      RenderContext &ctx, bool allowSectionBreaks = false,
                                      const QString &firstSecFtr1 = QString(),
                                      const QString &firstSecFtr2 = QString(),
                                      const QString &firstSecHdrDefault = QString())
{
    collectHeadingsForToc(pages, blocks, ctx.tocHeadings);
    QString xml;
    const PageGeom defaultGeom = ctx.currentGeom;
    bool inFirstSection = true;
    QString activeFtrDefault = firstSecFtr2;
    QString activeHdrDefault = firstSecHdrDefault;

    if (!pages.isEmpty()) {
        ctx.pagesRendered = pages.size();
        for (int i = 0; i < pages.size(); ++i) {
            const QJsonObject po = pages.at(i).isObject() ? pages.at(i).toObject() : QJsonObject();
            const PageGeom nextGeom = po.isEmpty() ? defaultGeom : resolvePageGeom(po, defaultGeom);

            if (i == 0) {
                ctx.currentGeom = nextGeom;
                ctx.landscape = nextGeom.landscape;
            } else {
                if (allowSectionBreaks && nextGeom != ctx.currentGeom) {
                    // Close previous section with exact OOXML section break paragraph
                    const QString closeFirst = inFirstSection ? firstSecFtr1 : QString();
                    xml += QStringLiteral("<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"20\" w:lineRule=\"exact\"/>");
                    xml += buildSectPrForGeom(ctx.currentGeom, ctx.includeGostFrame, closeFirst, activeFtrDefault, !inFirstSection, activeHdrDefault);
                    xml += QStringLiteral("</w:pPr></w:p>\n");
                    inFirstSection = false;
                    ctx.sectionsRendered++;
                    ctx.currentGeom = nextGeom;
                    ctx.landscape = nextGeom.landscape;
                    // Allocate a dedicated Form 6 footer aligned to the new section's width!
                    if (ctx.includeGostFrame) {
                        const int fNum = ctx.nextFooterNum++;
                        ExtraFooterPart efp;
                        efp.rId = QStringLiteral("rIdFtr%1").arg(fNum);
                        efp.fileName = QStringLiteral("footer%1.xml").arg(fNum);
                        efp.geom = nextGeom;
                        ctx.extraFooters.append(efp);
                        activeFtrDefault = efp.rId;
                    } else {
                        activeFtrDefault = firstSecFtr2;
                    }
                } else {
                    xml += renderPageBreakXml();
                }
            }

            if (pages.at(i).isObject()) {
                xml += renderPageObjectXml(po, ctx);
            } else if (pages.at(i).isString()) {
                xml += renderBlockXml(QJsonObject{{"type", QStringLiteral("paragraph")}, {"text", pages.at(i).toString()}}, ctx);
            }
        }
    }
    if (!blocks.isEmpty()) {
        if (!pages.isEmpty() && !xml.isEmpty()) {
            xml += renderPageBreakXml();
            ctx.pagesRendered++;
        }
        for (const QJsonValue &bv : blocks) {
            if (bv.isObject()) {
                xml += renderBlockXml(bv.toObject(), ctx);
            } else if (bv.isString() && !bv.toString().trimmed().isEmpty()) {
                xml += renderBlockXml(QJsonObject{{"type", QStringLiteral("paragraph")}, {"text", bv.toString()}}, ctx);
            }
        }
    }
    return xml;
}

// Helper for GOST R 21.101-2020 stamp table cells
static QString stampCellXml(int widthTwips,
                            const QString &text,
                            int halfPt,
                            bool bold,
                            const QString &align,
                            int gridSpan = 1,
                            const QString &vMerge = QString(),
                            const QString &fieldInstr = QString())
{
    QString xml;
    xml += QStringLiteral("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/>").arg(widthTwips);
    if (gridSpan > 1) xml += QStringLiteral("<w:gridSpan w:val=\"%1\"/>").arg(gridSpan);
    if (vMerge == QStringLiteral("restart")) xml += QStringLiteral("<w:vMerge w:val=\"restart\"/>");
    else if (vMerge == QStringLiteral("continue")) xml += QStringLiteral("<w:vMerge/>");
    xml += QStringLiteral("<w:vAlign w:val=\"center\"/></w:tcPr>");

    if (vMerge == QStringLiteral("continue")) {
        xml += QStringLiteral("<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"180\" w:lineRule=\"auto\"/></w:pPr></w:p></w:tc>");
        return xml;
    }

    auto makeRun = [&](const QString &t) {
        QString r = QStringLiteral("<w:r><w:rPr><w:rFonts w:ascii=\"Times New Roman\" w:hAnsi=\"Times New Roman\" w:cs=\"Times New Roman\"/>");
        if (bold) r += QStringLiteral("<w:b/>");
        r += QStringLiteral("<w:sz w:val=\"%1\"/><w:szCs w:val=\"%1\"/></w:rPr>").arg(halfPt);
        r += QStringLiteral("<w:t xml:space=\"preserve\">%1</w:t></w:r>").arg(xmlEsc(t));
        return r;
    };

    if (!fieldInstr.isEmpty()) {
        xml += QStringLiteral("<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"200\" w:lineRule=\"auto\"/><w:jc w:val=\"%1\"/></w:pPr>"
                              "<w:fldSimple w:instr=\" %2 \">%3</w:fldSimple></w:p></w:tc>")
                   .arg(align, fieldInstr, makeRun(text.isEmpty() ? QStringLiteral("1") : text));
        return xml;
    }

    const QStringList lines = text.split('\n');
    for (const QString &ln : lines) {
        xml += QStringLiteral("<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"200\" w:lineRule=\"auto\"/><w:jc w:val=\"%1\"/></w:pPr>%2</w:p>")
                   .arg(align, makeRun(ln));
    }
    xml += QStringLiteral("</w:tc>");
    return xml;
}

static bool loadLogoForStamp(const QString &filePath, double maxWidthMm, double maxHeightMm, EmbeddedImage &out, QStringList &warnings)
{
    if (filePath.trimmed().isEmpty() || !QFileInfo::exists(filePath)) {
        warnings.append(QStringLiteral("Логотип организации не найден: %1").arg(filePath));
        return false;
    }
    QImageReader reader(filePath);
    reader.setAutoTransform(true);
    const QImage img = reader.read();
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
        warnings.append(QStringLiteral("Не удалось декодировать логотип организации %1: %2").arg(filePath, reader.errorString()));
        return false;
    }

    const QString srcExt = QFileInfo(filePath).suffix().toLower();
    const bool noTransform = (reader.transformation() == QImageIOHandler::TransformationNone);
    QByteArray bytes;
    QString targetExt = QStringLiteral("png");
    if (noTransform && (srcExt == QStringLiteral("jpg") || srcExt == QStringLiteral("jpeg")) && QFileInfo(filePath).size() <= 4 * 1024 * 1024) {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly)) {
            bytes = f.readAll();
            targetExt = QStringLiteral("jpg");
        }
    } else if (noTransform && srcExt == QStringLiteral("png") && QFileInfo(filePath).size() <= 4 * 1024 * 1024) {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly)) {
            bytes = f.readAll();
            targetExt = QStringLiteral("png");
        }
    }
    if (bytes.isEmpty()) {
        QImage scaled = img;
        if (scaled.width() > 1200 || scaled.height() > 1200) {
            scaled = scaled.scaled(1200, 1200, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        QBuffer buf(&bytes);
        buf.open(QIODevice::WriteOnly);
        if (!scaled.save(&buf, "PNG")) {
            warnings.append(QStringLiteral("Не удалось закодировать логотип %1 в PNG.").arg(filePath));
            return false;
        }
        targetExt = QStringLiteral("png");
    }

    const double aspect = static_cast<double>(img.width()) / static_cast<double>(img.height());
    double wMm = maxWidthMm;
    double hMm = wMm / aspect;
    if (hMm > maxHeightMm) {
        hMm = maxHeightMm;
        wMm = hMm * aspect;
    }
    out.rId = QStringLiteral("rIdLogo1");
    out.ext = targetExt;
    out.fileName = QStringLiteral("logo1.%1").arg(targetExt);
    out.data = bytes;
    out.cxEmu = qMax<qint64>(108000, qRound64(wMm * 36000.0));
    out.cyEmu = qMax<qint64>(108000, qRound64(hMm * 36000.0));
    return true;
}

// GOST R 21.101-2020 Annex Zh, Form 5 (First page of text document: 185 x 40 mm, 8 rows x 5 mm)
static QByteArray buildGostForm5FooterXml(const QString &code,
                                          const QString &projectName,
                                          const QString &docTitle,
                                          const QString &stage,
                                          const QString &organization,
                                          const QString &developer,
                                          const QString &checker,
                                          const QString &gip,
                                          const QString &normControl,
                                          const QString &approver,
                                          const PageGeom &geom,
                                          int totalPages = 1,
                                          const EmbeddedImage *orgLogo = nullptr)
{
    const int tblInd = geom.stampTblInd();
    QString titleBlockText;
    if (!projectName.isEmpty() && !docTitle.isEmpty() && projectName.compare(docTitle, Qt::CaseInsensitive) != 0) {
        titleBlockText = projectName + QStringLiteral("\n") + docTitle;
    } else {
        titleBlockText = !docTitle.isEmpty() ? docTitle : projectName;
    }

    QString xml;
    xml += QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:ftr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">\n"
        "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"100\" w:lineRule=\"exact\"/></w:pPr></w:p>\n"
        "<w:tbl><w:tblPr>"
        "<w:tblW w:w=\"10482\" w:type=\"dxa\"/>"
        "<w:tblInd w:w=\"%1\" w:type=\"dxa\"/>"
        "<w:tblBorders>"
        "<w:top w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:left w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:bottom w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:right w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:insideH w:val=\"single\" w:sz=\"6\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:insideV w:val=\"single\" w:sz=\"6\" w:space=\"0\" w:color=\"000000\"/>"
        "</w:tblBorders>"
        "<w:tblLayout w:type=\"fixed\"/>"
        "<w:tblCellMar>"
        "<w:top w:w=\"10\" w:type=\"dxa\"/><w:left w:w=\"35\" w:type=\"dxa\"/>"
        "<w:bottom w:w=\"10\" w:type=\"dxa\"/><w:right w:w=\"35\" w:type=\"dxa\"/>"
        "</w:tblCellMar>"
        "</w:tblPr>\n"
        "<w:tblGrid>"
        "<w:gridCol w:w=\"567\"/><w:gridCol w:w=\"567\"/><w:gridCol w:w=\"567\"/><w:gridCol w:w=\"567\"/>"
        "<w:gridCol w:w=\"850\"/><w:gridCol w:w=\"567\"/>"
        "<w:gridCol w:w=\"3963\"/><w:gridCol w:w=\"850\"/><w:gridCol w:w=\"850\"/><w:gridCol w:w=\"1134\"/>"
        "</w:tblGrid>\n").arg(tblInd);

    auto rowOpen = []() {
        return QStringLiteral("<w:tr><w:trPr><w:cantSplit/><w:trHeight w:val=\"284\" w:hRule=\"exact\"/></w:trPr>");
    };

    // Row 1 (5mm): empty change cells | Cipher (cols 7-10, rows 1-2)
    xml += rowOpen();
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(6797, code, 22, true, QStringLiteral("center"), 4, QStringLiteral("restart"));
    xml += QStringLiteral("</w:tr>\n");

    // Row 2 (5mm): empty change cells | Cipher continue
    xml += rowOpen();
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(6797, QString(), 22, true, QStringLiteral("center"), 4, QStringLiteral("continue"));
    xml += QStringLiteral("</w:tr>\n");

    // Row 3 (5mm): Изм. | Кол.уч. | Лист | № док. | Подп. | Дата | Наименование (rows 3-8) | Стадия | Лист | Листов
    xml += rowOpen();
    xml += stampCellXml(567, QStringLiteral("Изм."), 14, false, QStringLiteral("center"));
    xml += stampCellXml(567, QStringLiteral("Кол.уч."), 14, false, QStringLiteral("center"));
    xml += stampCellXml(567, QStringLiteral("Лист"), 14, false, QStringLiteral("center"));
    xml += stampCellXml(567, QStringLiteral("№ док."), 14, false, QStringLiteral("center"));
    xml += stampCellXml(850, QStringLiteral("Подп."), 14, false, QStringLiteral("center"));
    xml += stampCellXml(567, QStringLiteral("Дата"), 14, false, QStringLiteral("center"));
    xml += stampCellXml(3963, titleBlockText, 19, true, QStringLiteral("center"), 1, QStringLiteral("restart"));
    xml += stampCellXml(850, QStringLiteral("Стадия"), 15, false, QStringLiteral("center"));
    xml += stampCellXml(850, QStringLiteral("Лист"), 15, false, QStringLiteral("center"));
    xml += stampCellXml(1134, QStringLiteral("Листов"), 15, false, QStringLiteral("center"));
    xml += QStringLiteral("</w:tr>\n");

    // Row 4 (5mm): Разраб. | dev | sig | date | title(cont) | Stage(r4-5) | PAGE(r4-5) | NUMPAGES(r4-5)
    xml += rowOpen();
    xml += stampCellXml(1134, QStringLiteral("Разраб."), 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(1134, developer, 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(3963, QString(), 19, true, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += stampCellXml(850, stage, 19, true, QStringLiteral("center"), 1, QStringLiteral("restart"));
    xml += stampCellXml(850, QStringLiteral("1"), 19, false, QStringLiteral("center"), 1, QStringLiteral("restart"), QStringLiteral("PAGE"));
    xml += stampCellXml(1134, QString::number(qMax(1, totalPages)), 19, false, QStringLiteral("center"), 1, QStringLiteral("restart"), QStringLiteral("NUMPAGES"));
    xml += QStringLiteral("</w:tr>\n");

    // Row 5 (5mm): Пров. | checker | sig | date | title(cont) | Stage(cont) | PAGE(cont) | NUMPAGES(cont)
    xml += rowOpen();
    xml += stampCellXml(1134, QStringLiteral("Пров."), 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(1134, checker, 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(3963, QString(), 19, true, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += stampCellXml(850, QString(), 19, true, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += stampCellXml(850, QString(), 19, false, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += stampCellXml(1134, QString(), 19, false, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += QStringLiteral("</w:tr>\n");

    // Row 6 (5mm): ГИП | gip | sig | date | title(cont) | Organization / Logo (cols 8-10, rows 6-8)
    xml += rowOpen();
    xml += stampCellXml(1134, QStringLiteral("ГИП"), 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(1134, gip, 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(3963, QString(), 19, true, QStringLiteral("center"), 1, QStringLiteral("continue"));
    if (orgLogo && !orgLogo->data.isEmpty()) {
        xml += QStringLiteral("<w:tc><w:tcPr><w:tcW w:w=\"2834\" w:type=\"dxa\"/><w:gridSpan w:val=\"3\"/><w:vMerge w:val=\"restart\"/><w:vAlign w:val=\"center\"/></w:tcPr>"
                              "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\"/><w:jc w:val=\"center\"/></w:pPr>"
                              "<w:r><w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\">"
                              "<wp:extent cx=\"%1\" cy=\"%2\"/>"
                              "<wp:effectExtent l=\"0\" t=\"0\" r=\"0\" b=\"0\"/>"
                              "<wp:docPr id=\"9001\" name=\"OrgLogo\"/>"
                              "<wp:cNvGraphicFramePr><a:graphicFrameLocks noChangeAspect=\"1\"/></wp:cNvGraphicFramePr>"
                              "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                              "<pic:pic>"
                              "<pic:nvPicPr><pic:cNvPr id=\"0\" name=\"%3\"/><pic:cNvPicPr/></pic:nvPicPr>"
                              "<pic:blipFill><a:blip r:embed=\"%4\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
                              "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"%1\" cy=\"%2\"/></a:xfrm>"
                              "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
                              "</pic:pic></a:graphicData></a:graphic>"
                              "</wp:inline></w:drawing></w:r></w:p>")
                   .arg(orgLogo->cxEmu)
                   .arg(orgLogo->cyEmu)
                   .arg(xmlEsc(orgLogo->fileName))
                   .arg(orgLogo->rId);
        if (!organization.trimmed().isEmpty()) {
            xml += QStringLiteral("<w:p><w:pPr><w:spacing w:before=\"15\" w:after=\"0\" w:line=\"160\" w:lineRule=\"auto\"/><w:jc w:val=\"center\"/></w:pPr>"
                                  "<w:r><w:rPr><w:rFonts w:ascii=\"Times New Roman\" w:hAnsi=\"Times New Roman\" w:cs=\"Times New Roman\"/><w:b/><w:sz w:val=\"14\"/><w:szCs w:val=\"14\"/></w:rPr>"
                                  "<w:t xml:space=\"preserve\">%1</w:t></w:r></w:p>")
                       .arg(xmlEsc(organization.trimmed()));
        }
        xml += QStringLiteral("</w:tc>");
    } else {
        xml += stampCellXml(2834, organization, 18, true, QStringLiteral("center"), 3, QStringLiteral("restart"));
    }
    xml += QStringLiteral("</w:tr>\n");

    // Row 7 (5mm): Н.контр. | normControl | sig | date | title(cont) | Org(cont)
    xml += rowOpen();
    xml += stampCellXml(1134, QStringLiteral("Н.контр."), 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(1134, normControl, 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(3963, QString(), 19, true, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += stampCellXml(2834, QString(), 18, true, QStringLiteral("center"), 3, QStringLiteral("continue"));
    xml += QStringLiteral("</w:tr>\n");

    // Row 8 (5mm): Утв. | approver | sig | date | title(cont) | Org(cont)
    xml += rowOpen();
    xml += stampCellXml(1134, QStringLiteral("Утв."), 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(1134, approver, 15, false, QStringLiteral("left"), 2);
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(3963, QString(), 19, true, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += stampCellXml(2834, QString(), 18, true, QStringLiteral("center"), 3, QStringLiteral("continue"));
    xml += QStringLiteral("</w:tr>\n");

    // Required trailing minimal paragraph inside <w:ftr> after <w:tbl> (ECMA-376)
    xml += QStringLiteral(
        "</w:tbl>\n"
        "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"2\" w:lineRule=\"exact\"/></w:pPr>"
        "<w:r><w:rPr><w:sz w:val=\"2\"/><w:szCs w:val=\"2\"/></w:rPr></w:r></w:p>\n"
        "</w:ftr>\n");
    return xml.toUtf8();
}

// GOST R 21.101-2020 Annex Zh, Form 6 (Subsequent pages of text document: 185 x 15 mm, 3 rows x 5 mm)
static QByteArray buildGostForm6FooterXml(const QString &code, const PageGeom &geom)
{
    const int tblInd = geom.stampTblInd();
    QString xml;
    xml += QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:ftr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
        "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"100\" w:lineRule=\"exact\"/></w:pPr></w:p>\n"
        "<w:tbl><w:tblPr>"
        "<w:tblW w:w=\"10482\" w:type=\"dxa\"/>"
        "<w:tblInd w:w=\"%1\" w:type=\"dxa\"/>"
        "<w:tblBorders>"
        "<w:top w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:left w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:bottom w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:right w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:insideH w:val=\"single\" w:sz=\"6\" w:space=\"0\" w:color=\"000000\"/>"
        "<w:insideV w:val=\"single\" w:sz=\"6\" w:space=\"0\" w:color=\"000000\"/>"
        "</w:tblBorders>"
        "<w:tblLayout w:type=\"fixed\"/>"
        "<w:tblCellMar>"
        "<w:top w:w=\"10\" w:type=\"dxa\"/><w:left w:w=\"35\" w:type=\"dxa\"/>"
        "<w:bottom w:w=\"10\" w:type=\"dxa\"/><w:right w:w=\"35\" w:type=\"dxa\"/>"
        "</w:tblCellMar>"
        "</w:tblPr>\n"
        "<w:tblGrid>"
        "<w:gridCol w:w=\"567\"/><w:gridCol w:w=\"567\"/><w:gridCol w:w=\"567\"/><w:gridCol w:w=\"567\"/>"
        "<w:gridCol w:w=\"850\"/><w:gridCol w:w=\"567\"/>"
        "<w:gridCol w:w=\"6230\"/><w:gridCol w:w=\"567\"/>"
        "</w:tblGrid>\n").arg(tblInd);

    auto rowOpen = []() {
        return QStringLiteral("<w:tr><w:trPr><w:cantSplit/><w:trHeight w:val=\"284\" w:hRule=\"exact\"/></w:trPr>");
    };

    // Row 1 (5mm): empty | Cipher (rows 1-3) | Лист
    xml += rowOpen();
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(6230, code, 22, true, QStringLiteral("center"), 1, QStringLiteral("restart"));
    xml += stampCellXml(567, QStringLiteral("Лист"), 14, false, QStringLiteral("center"));
    xml += QStringLiteral("</w:tr>\n");

    // Row 2 (5mm): empty | Cipher(cont) | PAGE (rows 2-3)
    xml += rowOpen();
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(850, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(567, QString(), 15, false, QStringLiteral("center"));
    xml += stampCellXml(6230, QString(), 22, true, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += stampCellXml(567, QStringLiteral("2"), 18, false, QStringLiteral("center"), 1, QStringLiteral("restart"), QStringLiteral("PAGE"));
    xml += QStringLiteral("</w:tr>\n");

    // Row 3 (5mm): Изм. | Кол.уч. | Лист | № док. | Подп. | Дата | Cipher(cont) | PAGE(cont)
    xml += rowOpen();
    xml += stampCellXml(567, QStringLiteral("Изм."), 14, false, QStringLiteral("center"));
    xml += stampCellXml(567, QStringLiteral("Кол.уч."), 14, false, QStringLiteral("center"));
    xml += stampCellXml(567, QStringLiteral("Лист"), 14, false, QStringLiteral("center"));
    xml += stampCellXml(567, QStringLiteral("№ док."), 14, false, QStringLiteral("center"));
    xml += stampCellXml(850, QStringLiteral("Подп."), 14, false, QStringLiteral("center"));
    xml += stampCellXml(567, QStringLiteral("Дата"), 14, false, QStringLiteral("center"));
    xml += stampCellXml(6230, QString(), 22, true, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += stampCellXml(567, QString(), 18, false, QStringLiteral("center"), 1, QStringLiteral("continue"));
    xml += QStringLiteral("</w:tr>\n");

    xml += QStringLiteral(
        "</w:tbl>\n"
        "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"2\" w:lineRule=\"exact\"/></w:pPr>"
        "<w:r><w:rPr><w:sz w:val=\"2\"/><w:szCs w:val=\"2\"/></w:rPr></w:r></w:p>\n"
        "</w:ftr>\n");
    return xml.toUtf8();
}

static QByteArray buildSettingsXml(bool hasGostFrame)
{
    // Note: Do NOT emit <w:updateFields w:val="true"/> because MS Word shows a scary
    // "This document contains fields that may refer to other files" confirmation popup on open.
    // Word still evaluates PAGE and NUMPAGES automatically during layout/print!
    QString xml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">");
    if (hasGostFrame) {
        // Keep top border anchored to body top (5mm from edge) while surrounding Form 5 / Form 6 footers
        xml += QStringLiteral("<w:bordersDoNotSurroundHeader/>");
    }
    xml += QStringLiteral("</w:settings>");
    return xml.toUtf8();
}

static QByteArray buildStylesXml(const QString &defaultFont = QStringLiteral("Times New Roman"),
                                 int defaultHalfPt = 24,
                                 const QString &defaultColor = QString(),
                                 const QString &headingColor = QString())
{
    const QString f = xmlEsc(defaultFont.isEmpty() ? QStringLiteral("Times New Roman") : defaultFont);
    const QString defColXml = !defaultColor.isEmpty()
        ? QStringLiteral("<w:color w:val=\"%1\"/>").arg(xmlEsc(defaultColor))
        : QString();
    const QString effHdrCol = !headingColor.isEmpty() ? headingColor : defaultColor;
    const QString hdrColXml = !effHdrCol.isEmpty()
        ? QStringLiteral("<w:color w:val=\"%1\"/>").arg(xmlEsc(effHdrCol))
        : QString();

    auto headingStyle = [&](int lvl, int halfPt) {
        return QStringLiteral(
            "<w:style w:type=\"paragraph\" w:styleId=\"Heading%1\">"
            "<w:name w:val=\"heading %1\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
            "<w:pPr><w:keepNext/><w:outlineLvl w:val=\"%2\"/></w:pPr>"
            "<w:rPr><w:rFonts w:ascii=\"%3\" w:hAnsi=\"%3\" w:cs=\"%3\"/><w:b/><w:bCs/>%4<w:sz w:val=\"%5\"/><w:szCs w:val=\"%5\"/></w:rPr>"
            "</w:style>").arg(lvl).arg(lvl - 1).arg(f, hdrColXml).arg(halfPt);
    };

    QString xml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:docDefaults><w:rPrDefault><w:rPr>"
        "<w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:cs=\"%1\"/>%2<w:sz w:val=\"%3\"/><w:szCs w:val=\"%3\"/>"
        "</w:rPr></w:rPrDefault></w:docDefaults>"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\">"
        "<w:name w:val=\"Normal\"/>"
        "<w:rPr><w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:cs=\"%1\"/>%2<w:sz w:val=\"%3\"/><w:szCs w:val=\"%3\"/></w:rPr>"
        "</w:style>").arg(f, defColXml).arg(defaultHalfPt);
    xml += headingStyle(1, qMax(28, defaultHalfPt + 4));
    xml += headingStyle(2, qMax(26, defaultHalfPt + 2));
    xml += headingStyle(3, qMax(24, defaultHalfPt));
    xml += headingStyle(4, qMax(22, defaultHalfPt));
    xml += headingStyle(5, qMax(20, defaultHalfPt));
    xml += headingStyle(6, qMax(18, defaultHalfPt));
    xml += QStringLiteral(
        "<w:style w:type=\"paragraph\" w:styleId=\"Quote\">"
        "<w:name w:val=\"Quote\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
        "<w:rPr><w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:cs=\"%1\"/><w:i/><w:iCs/>%2<w:sz w:val=\"%3\"/><w:szCs w:val=\"%3\"/></w:rPr>"
        "</w:style></w:styles>").arg(f, defColXml).arg(defaultHalfPt);
    return xml.toUtf8();
}

static QByteArray buildSimpleHeaderOrFooterXml(bool isHeader,
                                               const QString &text,
                                               bool includePageNumbers,
                                               const QString &align,
                                               const QString &fontName,
                                               int halfPtSize,
                                               const QString &color)
{
    const QString rootTag = isHeader ? QStringLiteral("w:hdr") : QStringLiteral("w:ftr");
    const QString effFont = xmlEsc(fontName.isEmpty() ? QStringLiteral("Times New Roman") : fontName);
    const QString effColor = (!color.isEmpty() && color != QStringLiteral("auto"))
        ? QStringLiteral("<w:color w:val=\"%1\"/>").arg(xmlEsc(color))
        : QString();
    const QString rPr = QStringLiteral("<w:rPr><w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:cs=\"%1\"/>%2<w:sz w:val=\"%3\"/><w:szCs w:val=\"%3\"/></w:rPr>")
        .arg(effFont, effColor).arg(qBound(12, halfPtSize, 48));

    QString inner;
    if (!text.trimmed().isEmpty()) {
        inner += QStringLiteral("<w:r>%1<w:t xml:space=\"preserve\">%2</w:t></w:r>")
            .arg(rPr, xmlEsc(text.trimmed()));
    }
    if (includePageNumbers) {
        if (!inner.isEmpty()) {
            inner += QStringLiteral("<w:r>%1<w:t xml:space=\"preserve\">   |   </w:t></w:r>").arg(rPr);
        }
        inner += QStringLiteral(
            "<w:r>%1<w:fldChar w:fldCharType=\"begin\"/></w:r>"
            "<w:r>%1<w:instrText xml:space=\"preserve\"> PAGE </w:instrText></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"separate\"/></w:r>"
            "<w:r>%1<w:t>1</w:t></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"end\"/></w:r>"
            "<w:r>%1<w:t xml:space=\"preserve\"> / </w:t></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"begin\"/></w:r>"
            "<w:r>%1<w:instrText xml:space=\"preserve\"> NUMPAGES </w:instrText></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"separate\"/></w:r>"
            "<w:r>%1<w:t>1</w:t></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"end\"/></w:r>").arg(rPr);
    }

    const QString xml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<%1 xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\"/><w:jc w:val=\"%2\"/></w:pPr>%3</w:p>"
        "</%1>").arg(rootTag, normAlign(align, QStringLiteral("center")), inner);
    return xml.toUtf8();
}

// Strict ECMA-376 CT_SectPr child order: headerReference -> footerReference -> type -> pgSz -> pgMar -> pgBorders -> cols -> titlePg
static QString buildSectPrForGeom(const PageGeom &geom, bool includeGostFrame,
                                  const QString &rIdFtrFirst, const QString &rIdFtrDefault,
                                  bool nextPageSection,
                                  const QString &rIdHdrDefault)
{
    QString xml = QStringLiteral("<w:sectPr>");
    if (!rIdHdrDefault.isEmpty()) {
        xml += QStringLiteral("<w:headerReference w:type=\"default\" r:id=\"%1\"/>").arg(rIdHdrDefault);
    }
    if (!rIdFtrFirst.isEmpty()) {
        xml += QStringLiteral("<w:footerReference w:type=\"first\" r:id=\"%1\"/>").arg(rIdFtrFirst);
    }
    if (!rIdFtrDefault.isEmpty()) {
        xml += QStringLiteral("<w:footerReference w:type=\"default\" r:id=\"%1\"/>").arg(rIdFtrDefault);
    }
    if (nextPageSection) {
        xml += QStringLiteral("<w:type w:val=\"nextPage\"/>");
    }
    if (geom.landscape) {
        xml += QStringLiteral("<w:pgSz w:w=\"%1\" w:h=\"%2\" w:orient=\"landscape\"/>").arg(geom.pageW()).arg(geom.pageH());
    } else {
        xml += QStringLiteral("<w:pgSz w:w=\"%1\" w:h=\"%2\"/>").arg(geom.pageW()).arg(geom.pageH());
    }
    if (includeGostFrame) {
        xml += QStringLiteral("<w:pgMar w:top=\"567\" w:right=\"567\" w:bottom=\"1134\" w:left=\"1417\" w:header=\"284\" w:footer=\"284\" w:gutter=\"0\"/>");
        const int bottomSpace = (!rIdFtrFirst.isEmpty() || !rIdFtrDefault.isEmpty()) ? 0 : 14;
        xml += QStringLiteral(
            "<w:pgBorders w:offsetFrom=\"text\" w:display=\"allPages\" w:zOrder=\"front\">"
            "<w:top w:val=\"single\" w:sz=\"12\" w:space=\"14\" w:color=\"000000\"/>"
            "<w:left w:val=\"single\" w:sz=\"12\" w:space=\"14\" w:color=\"000000\"/>"
            "<w:bottom w:val=\"single\" w:sz=\"12\" w:space=\"%1\" w:color=\"000000\"/>"
            "<w:right w:val=\"single\" w:sz=\"12\" w:space=\"14\" w:color=\"000000\"/>"
            "</w:pgBorders>").arg(bottomSpace);
    } else {
        const int mTop = geom.hasCustomMargins ? geom.marTop : 850;
        const int mRight = geom.hasCustomMargins ? geom.marRight : 567;
        const int mBottom = geom.hasCustomMargins ? geom.marBottom : 850;
        const int mLeft = geom.hasCustomMargins ? geom.marLeft : 1134;
        xml += QStringLiteral("<w:pgMar w:top=\"%1\" w:right=\"%2\" w:bottom=\"%3\" w:left=\"%4\" w:header=\"425\" w:footer=\"425\" w:gutter=\"0\"/>")
            .arg(mTop).arg(mRight).arg(mBottom).arg(mLeft);
    }
    if (geom.columns > 1) {
        xml += QStringLiteral("<w:cols w:num=\"%1\" w:space=\"425\"/>").arg(geom.columns);
    }
    if (!rIdFtrFirst.isEmpty()) {
        xml += QStringLiteral("<w:titlePg/>");
    }
    xml += QStringLiteral("</w:sectPr>\n");
    return xml;
}

static int scanNextRelIdNum(const QString &workDir)
{
    int maxNum = 10;
    QFile rf(workDir + QStringLiteral("/word/_rels/document.xml.rels"));
    if (rf.open(QIODevice::ReadOnly)) {
        const QString txt = QString::fromUtf8(rf.readAll());
        rf.close();
        static const QRegularExpression re(QStringLiteral("Id\\s*=\\s*\"rId(\\d+)\""));
        auto it = re.globalMatch(txt);
        while (it.hasNext()) {
            const int n = it.next().captured(1).toInt();
            if (n >= maxNum) maxNum = n + 1;
        }
    }
    return maxNum;
}

static int scanNextMediaIndex(const QString &workDir)
{
    int maxIdx = 1;
    QDir mediaDir(workDir + QStringLiteral("/word/media"));
    if (mediaDir.exists()) {
        static const QRegularExpression re(QStringLiteral("image(\\d+)\\."), QRegularExpression::CaseInsensitiveOption);
        for (const QString &fn : mediaDir.entryList(QDir::Files)) {
            const auto m = re.match(fn);
            if (m.hasMatch()) {
                const int n = m.captured(1).toInt();
                if (n >= maxIdx) maxIdx = n + 1;
            }
        }
    }
    return maxIdx;
}

static bool detectLandscapeFromDom(const QDomDocument &dom)
{
    const QDomNodeList pgSzList = dom.elementsByTagName(QStringLiteral("w:pgSz"));
    for (int i = 0; i < pgSzList.count(); ++i) {
        const QDomElement el = pgSzList.at(i).toElement();
        if (el.attribute(QStringLiteral("w:orient")).compare(QStringLiteral("landscape"), Qt::CaseInsensitive) == 0) {
            return true;
        }
        const int w = el.attribute(QStringLiteral("w:w")).toInt();
        const int h = el.attribute(QStringLiteral("w:h")).toInt();
        if (w > 0 && h > 0 && w > h) return true;
    }
    return false;
}

static void ensureDocumentNamespaces(QDomElement &docRoot)
{
    if (docRoot.isNull()) return;
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:w")))
        docRoot.setAttribute(QStringLiteral("xmlns:w"), QStringLiteral("http://schemas.openxmlformats.org/wordprocessingml/2006/main"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:r")))
        docRoot.setAttribute(QStringLiteral("xmlns:r"), QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:wp")))
        docRoot.setAttribute(QStringLiteral("xmlns:wp"), QStringLiteral("http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:a")))
        docRoot.setAttribute(QStringLiteral("xmlns:a"), QStringLiteral("http://schemas.openxmlformats.org/drawingml/2006/main"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:pic")))
        docRoot.setAttribute(QStringLiteral("xmlns:pic"), QStringLiteral("http://schemas.openxmlformats.org/drawingml/2006/picture"));
}

static bool insertFragmentIntoBody(QDomDocument &dom, QDomElement &body, const QString &fragmentXml, bool clearExistingBody)
{
    if (body.isNull()) return false;
    QDomElement docRoot = dom.documentElement();
    ensureDocumentNamespaces(docRoot);

    QDomElement sectPr = body.firstChildElement(QStringLiteral("w:sectPr"));
    if (clearExistingBody) {
        QList<QDomNode> toRemove;
        for (QDomNode n = body.firstChild(); !n.isNull(); n = n.nextSibling()) {
            if (n.isElement() && n.toElement().tagName() == QStringLiteral("w:sectPr")) continue;
            toRemove.append(n);
        }
        for (const QDomNode &n : toRemove) {
            body.removeChild(n);
        }
        sectPr = body.firstChildElement(QStringLiteral("w:sectPr"));
    }

    if (fragmentXml.trimmed().isEmpty()) return true;

    const QString wrapped = QStringLiteral(
        "<w:root xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">") +
        fragmentXml + QStringLiteral("</w:root>");

    QDomDocument fragDom;
    if (!AiOoxmlPackage::setDomContentPreserveSpaces(fragDom, wrapped)) {
        return false;
    }

    const QDomElement fragRoot = fragDom.documentElement();
    for (QDomNode n = fragRoot.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (!n.isElement()) continue;
        QDomNode imported = dom.importNode(n, true);
        if (!sectPr.isNull()) {
            body.insertBefore(imported, sectPr);
        } else {
            body.appendChild(imported);
        }
    }
    return true;
}

static void injectMediaAndRelsIntoWorkDir(const QString &workDir, const QList<EmbeddedImage> &images)
{
    if (images.isEmpty()) return;

    const QString mediaDirPath = workDir + QStringLiteral("/word/media");
    QDir().mkpath(mediaDirPath);
    bool needPngType = false;
    bool needJpgType = false;

    for (const EmbeddedImage &img : images) {
        QFile mf(mediaDirPath + QStringLiteral("/") + img.fileName);
        if (mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            mf.write(img.data);
            mf.close();
        }
        if (img.ext == QStringLiteral("png")) needPngType = true;
        if (img.ext == QStringLiteral("jpg") || img.ext == QStringLiteral("jpeg")) needJpgType = true;
    }

    // Update word/_rels/document.xml.rels
    const QString relsDirPath = workDir + QStringLiteral("/word/_rels");
    QDir().mkpath(relsDirPath);
    const QString relsPath = relsDirPath + QStringLiteral("/document.xml.rels");
    QDomDocument relsDom;
    if (QFileInfo::exists(relsPath)) {
        QFile rf(relsPath);
        if (rf.open(QIODevice::ReadOnly)) {
            AiOoxmlPackage::setDomContent(relsDom, &rf);
            rf.close();
        }
    }
    if (relsDom.documentElement().isNull()) {
        relsDom.setContent(QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>"));
    }
    QDomElement relsRoot = relsDom.documentElement();
    for (const EmbeddedImage &img : images) {
        QDomElement rel = relsDom.createElement(QStringLiteral("Relationship"));
        rel.setAttribute(QStringLiteral("Id"), img.rId);
        rel.setAttribute(QStringLiteral("Type"), QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/image"));
        rel.setAttribute(QStringLiteral("Target"), QStringLiteral("media/") + img.fileName);
        relsRoot.appendChild(rel);
    }
    {
        QFile rf(relsPath);
        if (rf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            rf.write(relsDom.toByteArray(-1));
            rf.close();
        }
    }

    // Ensure [Content_Types].xml declares png / jpg default extensions
    const QString ctPath = workDir + QStringLiteral("/[Content_Types].xml");
    QDomDocument ctDom;
    {
        QFile cf(ctPath);
        if (cf.open(QIODevice::ReadOnly)) {
            AiOoxmlPackage::setDomContent(ctDom, &cf);
            cf.close();
        }
    }
    if (!ctDom.documentElement().isNull()) {
        QDomElement ctRoot = ctDom.documentElement();
        auto hasDefaultExt = [&](const QString &ext) -> bool {
            const QDomNodeList defs = ctRoot.elementsByTagName(QStringLiteral("Default"));
            for (int i = 0; i < defs.count(); ++i) {
                if (defs.at(i).toElement().attribute(QStringLiteral("Extension")).compare(ext, Qt::CaseInsensitive) == 0) {
                    return true;
                }
            }
            return false;
        };
        if (needPngType && !hasDefaultExt(QStringLiteral("png"))) {
            QDomElement d = ctDom.createElement(QStringLiteral("Default"));
            d.setAttribute(QStringLiteral("Extension"), QStringLiteral("png"));
            d.setAttribute(QStringLiteral("ContentType"), QStringLiteral("image/png"));
            ctRoot.insertBefore(d, ctRoot.firstChild());
        }
        if (needJpgType && !hasDefaultExt(QStringLiteral("jpg"))) {
            QDomElement d = ctDom.createElement(QStringLiteral("Default"));
            d.setAttribute(QStringLiteral("Extension"), QStringLiteral("jpg"));
            d.setAttribute(QStringLiteral("ContentType"), QStringLiteral("image/jpeg"));
            ctRoot.insertBefore(d, ctRoot.firstChild());
        }
        QFile cf(ctPath);
        if (cf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            cf.write(ctDom.toByteArray(-1));
            cf.close();
        }
    }
}

static void injectHyperlinksIntoWorkDir(const QString &workDir, const QList<EmbeddedHyperlink> &hyperlinks)
{
    if (hyperlinks.isEmpty()) return;
    const QString relsDirPath = workDir + QStringLiteral("/word/_rels");
    QDir().mkpath(relsDirPath);
    const QString relsPath = relsDirPath + QStringLiteral("/document.xml.rels");
    QDomDocument relsDom;
    if (QFileInfo::exists(relsPath)) {
        QFile rf(relsPath);
        if (rf.open(QIODevice::ReadOnly)) {
            AiOoxmlPackage::setDomContent(relsDom, &rf);
            rf.close();
        }
    }
    if (relsDom.documentElement().isNull()) {
        relsDom.setContent(QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>"));
    }
    QDomElement relsRoot = relsDom.documentElement();
    for (const EmbeddedHyperlink &hl : hyperlinks) {
        QDomElement rel = relsDom.createElement(QStringLiteral("Relationship"));
        rel.setAttribute(QStringLiteral("Id"), hl.rId);
        rel.setAttribute(QStringLiteral("Type"), QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink"));
        rel.setAttribute(QStringLiteral("Target"), hl.url);
        rel.setAttribute(QStringLiteral("TargetMode"), QStringLiteral("External"));
        relsRoot.appendChild(rel);
    }
    QFile rf(relsPath);
    if (rf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        rf.write(relsDom.toByteArray(-1));
        rf.close();
    }
}

} // namespace WordOoxml

namespace {

/// Path of the main part of an unpacked Word document, as _rels/.rels names it.
QString wordMainPart(const QString &workDir)
{
    QFile f(workDir + QStringLiteral("/_rels/.rels"));
    QDomDocument d;
    if (f.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContent(d, &f)) {
        for (QDomElement r = d.documentElement().firstChildElement(); !r.isNull(); r = r.nextSiblingElement()) {
            if (r.attribute(QStringLiteral("Type")).endsWith(QLatin1String("/officeDocument"))) return QDir::cleanPath(QStringLiteral("/") + r.attribute(QStringLiteral("Target"))).mid(1);
        }
    }
    return QStringLiteral("word/document.xml");
}

/// Gives the main part another name inside the same folder: the file, its relationships, the root relationship and the content type.
bool renameWordMainPart(const QString &workDir, const QString &from, const QString &to)
{
    if (from.section(QLatin1Char('/'), 0, -2) != to.section(QLatin1Char('/'), 0, -2)) return false;
    const QString a = workDir + QLatin1Char('/') + from, b = workDir + QLatin1Char('/') + to;
    if (QFileInfo::exists(b) || !QFile::rename(a, b)) return false;
    const QString relA = workDir + QLatin1Char('/') + AiWordXml::relsPathFor(from);
    if (QFileInfo::exists(relA)) QFile::rename(relA, workDir + QLatin1Char('/') + AiWordXml::relsPathFor(to));
    auto patch = [&](const QString &file, const char *attr) {
        QFile f(workDir + file);
        QDomDocument d;
        if (!f.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContent(d, &f)) return;
        f.close();
        for (QDomElement e = d.documentElement().firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
            const QString v = e.attribute(QString::fromLatin1(attr));
            if (!v.isEmpty() && QDir::cleanPath(QStringLiteral("/") + v).mid(1).compare(from, Qt::CaseInsensitive) == 0) e.setAttribute(QString::fromLatin1(attr), (v.startsWith(QLatin1Char('/')) ? QStringLiteral("/") : QString()) + to);
        }
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(d.toByteArray(-1));
    };
    patch(QStringLiteral("/_rels/.rels"), "Target");
    patch(QStringLiteral("/[Content_Types].xml"), "PartName");
    return true;
}

/// Headers, footers and notes of an unpacked document: those the main part refers to and those with the usual names.
QStringList wordTextParts(const QString &workDir)
{
    QStringList out;
    QFile f(workDir + QStringLiteral("/word/_rels/document.xml.rels"));
    QDomDocument d;
    if (f.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContent(d, &f)) {
        for (QDomElement r = d.documentElement().firstChildElement(); !r.isNull(); r = r.nextSiblingElement()) {
            const QString type = r.attribute(QStringLiteral("Type")).section(QLatin1Char('/'), -1);
            if (type != QLatin1String("header") && type != QLatin1String("footer") && type != QLatin1String("footnotes") && type != QLatin1String("endnotes")) continue;
            const QString target = r.attribute(QStringLiteral("Target"));
            const QString path = target.startsWith(QLatin1Char('/')) ? target.mid(1) : QDir::cleanPath(QStringLiteral("word/") + target);
            if (!out.contains(path) && QFileInfo::exists(workDir + QLatin1Char('/') + path)) out.append(path);
        }
    }
    for (const QString &n : QDir(workDir + QStringLiteral("/word")).entryList({QStringLiteral("header*.xml"), QStringLiteral("footer*.xml"), QStringLiteral("footnotes.xml"), QStringLiteral("endnotes.xml")}, QDir::Files)) {
        if (!out.contains(QStringLiteral("word/") + n)) out.append(QStringLiteral("word/") + n);
    }
    out.sort();
    return out;
}

} // namespace

QJsonObject AiCadOfficeEngine::editWordDocument(const QJsonObject &rawArgs)
{
    QJsonObject args = rawArgs;
    const QString specStr = args.value(QStringLiteral("spec_json")).toString().trimmed();
    if (!specStr.isEmpty()) {
        const QJsonDocument sdoc = QJsonDocument::fromJson(specStr.toUtf8());
        if (sdoc.isObject()) {
            const QJsonObject sobj = sdoc.object();
            for (auto it = sobj.constBegin(); it != sobj.constEnd(); ++it) {
                if (!args.contains(it.key()) || args.value(it.key()).isNull()) {
                    args.insert(it.key(), it.value());
                }
            }
        }
        args.remove(QStringLiteral("spec_json"));
    }

    const int plotId = args.value("plot_id").toInt(0);
    QString srcPath = args.value("file_path").toString().trimmed();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QString downloadedSrc;
    QString convertedSrcDocx;
    QString origExt = QStringLiteral("docx");
    QString baseName = QString("word_edited_%1").arg(uid);
    if (plotId > 0) {
        auto *host = AiHostRegistry::host();
        AiHostDocumentInfo docInfo;
        if (host->getDocumentInfo(plotId, docInfo)) {
            QString slug = docInfo.code.trimmed();
            if (slug.isEmpty()) slug = QString("doc_%1").arg(plotId);
            slug.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
            while (slug.contains(QStringLiteral("__"))) slug.replace(QStringLiteral("__"), QStringLiteral("_"));
            baseName = slug + "_edited_" + uid;
            QString e = docInfo.extension.trimmed().toLower();
            while (e.startsWith('.')) e.remove(0, 1);
            if (!e.isEmpty()) origExt = e;
        }
        downloadedSrc = defaultTempDir() + QString("src_%1_%2.%3").arg(uid).arg(plotId).arg(origExt);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, downloadedSrc, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QString("Не удалось скачать Word-документ #%1.").arg(plotId) : dlErr);
        }
        srcPath = downloadedSrc;
    } else if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) {
        return makeError("Укажите существующий plot_id или file_path (.docx / .doc / .rtf).");
    } else {
        origExt = QFileInfo(srcPath).suffix().toLower();
        const QString hint = args.value("_base_name_hint").toString().trimmed();
        baseName = (hint.isEmpty() ? QFileInfo(srcPath).completeBaseName() : hint) + "_edited_" + uid;
    }

    auto cleanupTemps = [&]() {
        if (!downloadedSrc.isEmpty()) QFile::remove(downloadedSrc);
        if (!convertedSrcDocx.isEmpty()) QFile::remove(convertedSrcDocx);
    };

    // Detect real container by magic bytes — legacy .doc (OLE2) and .rtf are auto-converted via Word COM
    QByteArray magic;
    {
        QFile mf(srcPath);
        if (mf.open(QIODevice::ReadOnly)) {
            magic = mf.read(16);
            mf.close();
        }
    }
    static const unsigned char kOleMagic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    const bool isZipMagic = magic.startsWith("PK\x03\x04");
    const bool isOleMagic = magic.size() >= 8 && memcmp(magic.constData(), kOleMagic, 8) == 0;
    const bool isRtfMagic = magic.trimmed().startsWith("{\\rtf");
    const bool isPdfMagic = magic.startsWith("%PDF-");

    if (isPdfMagic) {
        cleanupTemps();
        return makeError(QStringLiteral("Документ #%1 имеет формат PDF, а не Word (.docx/.doc). Редактирование через edit_word_document неприменимо.").arg(plotId));
    }

    bool convertedFromLegacy = false;
    QString editableDocxPath = srcPath;
    if (!isZipMagic) {
        if (isOleMagic || isRtfMagic || origExt == "doc" || origExt == "rtf") {
            QString comErr;
#ifdef Q_OS_WIN
            convertedSrcDocx = defaultTempDir() + QString("edit_conv_%1.docx").arg(uid);
            if (convertLegacyOfficeViaCom(srcPath, convertedSrcDocx, false, &comErr, 16)) {
                editableDocxPath = convertedSrcDocx;
                convertedFromLegacy = true;
            }
#endif
            if (!convertedFromLegacy) {
                cleanupTemps();
                return makeError(QStringLiteral("Документ имеет старый формат (.%1), а для его редактирования требуется конвертация через Microsoft Word COM (%2). "
                                                "Пересохраните документ в .docx или проверьте установку Microsoft Word.")
                                     .arg(origExt, comErr.isEmpty() ? QStringLiteral("Word COM недоступен") : comErr));
            }
        } else {
            cleanupTemps();
            return makeError(QStringLiteral("Файл не является документом Word (.docx/.doc/.rtf): расширение .%1, размер %2 байт.")
                                 .arg(origExt).arg(QFileInfo(srcPath).size()));
        }
    }

    const bool inPlaceAllowed = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false);
    auto canInPlaceOffice = [&]() -> bool {
        if (!inPlaceAllowed || plotId > 0 || convertedFromLegacy || srcPath.trimmed().isEmpty()) {
            return false;
        }
        const QJsonArray wRootsArr = args.value(QStringLiteral("_allowed_write_roots")).toArray();
        if (wRootsArr.isEmpty()) return true;
        QStringList roots;
        for (const QJsonValue &v : wRootsArr) {
            if (v.isString() && !v.toString().trimmed().isEmpty()) roots.append(v.toString());
        }
        const QString srcCanon = AiFileBoundaryPolicy::resolveCanonicalPath(srcPath, false);
        return !srcCanon.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(srcCanon, roots);
    };

    QString outPath = args.value("output_path").toString().trimmed();
    const bool wantLegacyDocOut = convertedFromLegacy && origExt == "doc" &&
                                  (outPath.isEmpty() || outPath.endsWith(QStringLiteral(".doc"), Qt::CaseInsensitive));
    if (outPath.isEmpty()) {
        if (canInPlaceOffice() && !wantLegacyDocOut) {
            outPath = srcPath;
        } else {
            const QString defaultOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, defaultTempDir());
            outPath = defaultOutDir + QStringLiteral("%1_%2%3")
                          .arg(baseName, uid, wantLegacyDocOut ? QStringLiteral(".doc") : QStringLiteral(".docx"));
        }
    }

    AiOoxmlWorkDir workTempDir(QStringLiteral("edit_docx"));
    if (!workTempDir.isValid()) {
        cleanupTemps();
        return makeError(QStringLiteral("Не удалось создать временный каталог для редактирования .docx."));
    }
    const QString workDir = workTempDir.path();
    QString err;
    if (!extractZipToDir(editableDocxPath, workDir, &err)) {
        cleanupTemps();
        return makeError(err);
    }
    const QString mainPart = wordMainPart(workDir);
    const bool mainRenamed = mainPart != QLatin1String("word/document.xml") && renameWordMainPart(workDir, mainPart, QStringLiteral("word/document.xml"));
    if (!QFileInfo::exists(workDir + QStringLiteral("/word/document.xml"))) {
        cleanupTemps();
        return makeError(QStringLiteral("В файле нет основной части документа Word (%1).").arg(mainPart));
    }

    const QJsonObject replacements = args.value("replacements").toObject();
    const QJsonArray appendParagraphs = args.value("append_paragraphs").toArray();
    QJsonArray appendTableRows = args.value("append_table_rows").toArray();
    if (!appendTableRows.isEmpty() && !appendTableRows.at(0).isArray() && !appendTableRows.at(0).isObject()) {
        appendTableRows = QJsonArray{QJsonValue(appendTableRows)};
    }
    const QJsonArray appendBlocks = args.value("append_blocks").toArray();
    const QJsonArray pagesArr = args.value("pages").toArray();
    const QJsonArray blocksArr = args.value("blocks").toArray();
    const bool replaceBodyKeepFrame = args.value("replace_body_keep_frame").toBool(false);
    const bool trackChangesMode = args.value("track_changes").toBool(false);
    const QString author = args.value("author").toString(QStringLiteral("ИИ-Инженер"));
    const int tableIndex = args.value("table_index").toInt(0);

    int replacedCount = 0;
    int ommlSkippedMatches = 0;
    QStringList skippedOmmlKeys;
    int paragraphsAdded = 0;
    int rowsAdded = 0;
    int nextRevId = 1;
    auto reserveRevisionIds = [&]() {
        AiOoxmlIdAllocator ids;
        ids.scanWorkDir(workDir);
        nextRevId = qMax(nextRevId, int(ids.nextRevisionId()));
    };
    if (trackChangesMode) reserveRevisionIds();
    AiWordProEngine::AdvancedEditStats advStats;
    if (QFile f(workDir + QStringLiteral("/word/_rels/document.xml.rels")); f.open(QIODevice::ReadOnly)) {
        QDomDocument rels;
        rels.setContent(&f);
        for (QDomElement r = rels.documentElement().firstChildElement(); !r.isNull(); r = r.nextSiblingElement()) {
            const QString target = r.attribute(QStringLiteral("Target")).section(QLatin1Char('#'), 0, 0);
            if (target.isEmpty() || r.attribute(QStringLiteral("TargetMode")) == QLatin1String("External")) continue;
            const QString part = target.startsWith(QLatin1Char('/')) ? target.mid(1) : QDir::cleanPath(QStringLiteral("word/") + target);
            if (QFileInfo::exists(workDir + QLatin1Char('/') + part)) continue;
            const QString text = lostWordPart(r.attribute(QStringLiteral("Type")), part);
            if (!text.isEmpty()) advStats.warnings.append(text);
        }
    }
    WordOoxml::RenderContext renderCtx;
    renderCtx.nextRelIdNum = WordOoxml::scanNextRelIdNum(workDir);
    renderCtx.nextImgIndex = WordOoxml::scanNextMediaIndex(workDir);
    renderCtx.includeGostFrame = false; // Default to clean universal blocks unless host template dictates otherwise
    WordOoxml::detectDefaultFontFromWorkDir(workDir, renderCtx.defaultFont, renderCtx.defaultHalfPt);
    {
        const QString explicitFont = args.value(QStringLiteral("default_font")).toString().trimmed();
        if (!explicitFont.isEmpty()) renderCtx.defaultFont = explicitFont;
        if (args.contains(QStringLiteral("default_font_size_pt")) && args.value(QStringLiteral("default_font_size_pt")).isDouble()) {
            renderCtx.defaultHalfPt = qBound(10, qRound(args.value(QStringLiteral("default_font_size_pt")).toDouble(12.0) * 2.0), 144);
        }
    }

    auto collectOmmlSkippedMatches = [&](const QDomDocument &dom) {
        if (replacements.isEmpty()) return;
        QStringList keys;
        keys.reserve(replacements.size());
        for (auto it = replacements.constBegin(); it != replacements.constEnd(); ++it) {
            const QString k = it.key();
            if (!k.isEmpty() && replacements.value(k).toVariant().toString() != k) {
                keys.append(k);
            }
        }
        if (keys.isEmpty()) return;
        std::sort(keys.begin(), keys.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
        QStringList escaped;
        escaped.reserve(keys.size());
        for (const QString &k : keys) escaped.append(QRegularExpression::escape(k));
        const QRegularExpression re(escaped.join(QLatin1Char('|')));

        // Read-only scan of protected OMML math nodes (<m:oMath> / <m:oMathPara>) — NEVER modifies them!
        auto localOf = [](const QDomElement &el) -> QString {
            const QString t = el.tagName();
            const int c = t.indexOf(QLatin1Char(':'));
            return c >= 0 ? t.mid(c + 1) : t;
        };
        std::function<void(const QDomElement &, QString &)> collectMathText = [&](const QDomElement &node, QString &buf) {
            for (QDomElement ch = node.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (ch.tagName() == QLatin1String("m:t") ||
                    (ch.tagName().startsWith(QLatin1String("m:")) && localOf(ch) == QLatin1String("t"))) {
                    buf += ch.text();
                } else {
                    collectMathText(ch, buf);
                }
            }
        };
        std::function<void(const QDomElement &)> scanNode = [&](const QDomElement &node) {
            for (QDomElement ch = node.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                const QString loc = localOf(ch);
                const QString tName = ch.tagName();
                if (tName == QLatin1String("m:oMath") || tName == QLatin1String("m:oMathPara") ||
                    (tName.startsWith(QLatin1String("m:")) && (loc == QLatin1String("oMath") || loc == QLatin1String("oMathPara")))) {
                    // Only scan outermost oMathPara / standalone oMath to avoid double counting
                    QString mathText;
                    collectMathText(ch, mathText);
                    if (!mathText.isEmpty()) {
                        auto mit = re.globalMatch(mathText);
                        while (mit.hasNext()) {
                            const QString matched = mit.next().captured(0);
                            ++ommlSkippedMatches;
                            if (!skippedOmmlKeys.contains(matched)) skippedOmmlKeys.append(matched);
                        }
                    }
                    continue;
                }
                scanNode(ch);
            }
        };
        scanNode(dom.documentElement());
    };

    AiWordXml::TextRules rules;
    for (auto it = replacements.constBegin(); it != replacements.constEnd(); ++it) rules.add(it.key(), it.value().toVariant().toString());
    rules.sort();
    AiWordXml::TextRules trackedRules; // always recorded as changes, whatever the mode
    const QJsonObject trackedOnly = args.value(QStringLiteral("tracked_replacements")).toObject();
    for (auto it = trackedOnly.constBegin(); it != trackedOnly.constEnd(); ++it) trackedRules.add(it.key(), it.value().toVariant().toString());
    trackedRules.sort();
    if (!trackedRules.list.isEmpty()) reserveRevisionIds();
    int crossingMatches = 0;
    QStringList boundControls;
    auto applyReplacementsToDom = [&](QDomDocument &dom, const AiWordXml::TextRules &what, bool tracked) {
        if (what.list.isEmpty()) return;
        QList<AiWordXml::ParagraphRef> paras;
        AiWordXml::collectParagraphs(dom.documentElement(), paras);
        const AiWordXml::RevisionStamp stamp{author.trimmed().isEmpty() ? QStringLiteral("ИИ-Инженер") : author.trimmed(), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)};
        for (const auto &r : std::as_const(paras)) {
            if (!r.copy) crossingMatches += what.countCrossing(AiWordXml::paragraphText(r.p).text);
            const int n = tracked ? AiWordXml::trackReplacements(dom, r.p, what, stamp, [&]() { return QString::number(nextRevId++); })
                                  : AiWordXml::replaceInParagraph(dom, r.p, what);
            if (n == 0) continue;
            if (!r.copy) (tracked ? advStats.trackedChangesApplied : replacedCount) += n;
            // Word fills a bound control from its data when the file is opened, so the new text would not last
            auto bound = [&](const QDomElement &sdt) {
                const QDomElement pr = AiWordXml::childByLocal(sdt, QStringLiteral("sdtPr"));
                if (AiWordXml::childByLocal(pr, QStringLiteral("dataBinding")).isNull()) return;
                QString name = AiWordXml::mpAttrLocal(AiWordXml::childByLocal(pr, QStringLiteral("alias")), QStringLiteral("val"));
                if (name.isEmpty()) name = AiWordXml::mpAttrLocal(AiWordXml::childByLocal(pr, QStringLiteral("tag")), QStringLiteral("val"));
                if (!boundControls.contains(name)) boundControls.append(name);
            };
            for (QDomNode up = r.p.parentNode(); !up.isNull(); up = up.parentNode()) if (AiWordXml::mpLocalTag(up.toElement()) == QLatin1String("sdt")) bound(up.toElement());
            QList<QDomElement> inner;
            AiWordXml::collectByLocal(r.p, QStringLiteral("sdt"), inner);
            for (const QDomElement &s : std::as_const(inner)) bound(s);
        }
    };

    // Process document.xml, headers, footers, footnotes, and endnotes
    const QStringList xmlTargets = QStringList{QStringLiteral("word/document.xml")} + wordTextParts(workDir);
    QSet<int> headerCellsDone;

    for (const QString &relXml : xmlTargets) {
        const QString fullXml = workDir + "/" + relXml;
        QFile f(fullXml);
        if (!f.open(QIODevice::ReadOnly)) continue;
        QDomDocument dom;
        // CRITICAL: PreserveSpacingOnlyNodes keeps <w:t xml:space="preserve"> </w:t> single-space runs intact!
        QString why;
        if (!AiOoxmlPackage::setDomContentPreserveSpaces(dom, &f, &why)) {
            cleanupTemps();
            return makeError(QStringLiteral("Файл не изменён: часть документа Word (%1) повреждена и не читается: %2.").arg(relXml, why));
        }
        f.close();
        const QByteArray before = dom.toByteArray(-1);

        collectOmmlSkippedMatches(dom);

        if (relXml == "word/document.xml") {
            QDomElement body = dom.documentElement().firstChildElement("w:body");
            renderCtx.landscape = WordOoxml::detectLandscapeFromDom(dom);
            renderCtx.currentGeom.landscape = renderCtx.landscape;
            renderCtx.includeGostFrame = !dom.elementsByTagName(QStringLiteral("w:pgBorders")).isEmpty();

            if (replaceBodyKeepFrame && !body.isNull()) {
                QJsonArray effectiveBlocks = blocksArr;
                if (effectiveBlocks.isEmpty() && !appendBlocks.isEmpty()) {
                    effectiveBlocks = appendBlocks;
                }
                const QString frag = WordOoxml::renderPagesOrBlocksXml(pagesArr, effectiveBlocks, renderCtx);
                WordOoxml::insertFragmentIntoBody(dom, body, frag, true);
                applyReplacementsToDom(dom, rules, false);
            } else {
                applyReplacementsToDom(dom, rules, trackChangesMode);
                applyReplacementsToDom(dom, trackedRules, true);

                // Append rows to an existing table preserving last row's GOST formatting
                // (uses unified AiWordProEngine::collectIndexedTables + prepareClonedTableRow)
                if (!appendTableRows.isEmpty() && !body.isNull()) {
                    const QList<QDomElement> tbls = AiWordProEngine::collectIndexedTables(body);
                    if (tableIndex < 0 || tableIndex >= tbls.size()) {
                        advStats.warnings.append(QStringLiteral("append_table_rows: таблицы #%1 нет (в документе таблиц: %2), строки не добавлены.").arg(tableIndex).arg(tbls.size()));
                    } else {
                        const int idx = tableIndex;
                        QDomElement tbl = tbls[idx];
                        QDomElement lastTr;
                        const QList<QDomElement> rowsNow = AiWordXml::tableRows(tbl);
                        if (!rowsNow.isEmpty()) lastTr = rowsNow.last();
                        if (!lastTr.isNull()) {
                            for (const QJsonValue &rv : appendTableRows) {
                                const QJsonArray cellsVals = rv.toArray();
                                QDomElement newTr = lastTr.cloneNode(true).toElement();
                                AiWordProEngine::prepareClonedTableRow(newTr);
                                lastTr.parentNode().insertAfter(newTr, lastTr);
                                lastTr = newTr;
                                const int cells = int(AiWordXml::rowCells(newTr).size());
                                int vis = 0, cIdx = 0;
                                for (const QDomElement &tc : AiWordXml::rowCells(newTr)) {
                                    AiWordProEngine::setTableCellText(dom, tbl, int(AiWordXml::tableRows(tbl).indexOf(newTr)), vis, cIdx < cellsVals.size() ? cellsVals.at(cIdx).toVariant().toString() : QString());
                                    vis += qMax(1, tc.firstChildElement(QStringLiteral("w:tcPr")).firstChildElement(QStringLiteral("w:gridSpan")).attribute(QStringLiteral("w:val"), QStringLiteral("1")).toInt());
                                    ++cIdx;
                                }
                                QStringList lost;
                                for (int k = cells; k < cellsVals.size(); ++k) if (!cellsVals.at(k).toVariant().toString().trimmed().isEmpty()) lost.append(cellsVals.at(k).toVariant().toString());
                                if (!lost.isEmpty()) advStats.warnings.append(QStringLiteral("append_table_rows: в строке таблицы #%1 нет места для значений: «%2».").arg(tableIndex).arg(lost.join(QStringLiteral("»; «"))));
                                rowsAdded++;
                            }
                        }
                    }
                }

                // Append plain paragraphs right before <w:sectPr>
                if (!appendParagraphs.isEmpty() && !body.isNull()) {
                    const QDomElement sectPr = body.firstChildElement("w:sectPr");
                    for (const QJsonValue &pv : appendParagraphs) {
                        QDomElement p = dom.createElement("w:p");
                        QDomElement r = dom.createElement("w:r");
                        for (const QDomElement &n : AiWordXml::textNodes(dom, QStringLiteral("w:"), AiWordXml::xmlSafeText(pv.toVariant().toString()))) r.appendChild(n);
                        p.appendChild(r);
                        if (!sectPr.isNull()) body.insertBefore(p, sectPr);
                        else body.appendChild(p);
                        paragraphsAdded++;
                    }
                }

                // Append structured blocks / pages (headings, paragraphs, lists, GOST tables, images, page breaks)
                if ((!appendBlocks.isEmpty() || !pagesArr.isEmpty() || !blocksArr.isEmpty()) && !body.isNull()) {
                    QJsonArray combinedBlocks = blocksArr;
                    for (const QJsonValue &bv : appendBlocks) combinedBlocks.append(bv);
                    const QString frag = WordOoxml::renderPagesOrBlocksXml(pagesArr, combinedBlocks, renderCtx);
                    WordOoxml::insertFragmentIntoBody(dom, body, frag, false);
                }
            }

            // Apply advanced structural / table / DOCPROPERTY / Comments / Track Changes operations
            auto renderBlocksCb = [&](const QJsonArray &blks, bool land) -> QString {
                renderCtx.landscape = land;
                renderCtx.currentGeom.landscape = land;
                return WordOoxml::renderPagesOrBlocksXml(QJsonArray(), blks, renderCtx);
            };
            QJsonObject otherEdits = args;
            otherEdits.remove(QStringLiteral("tracked_replacements")); // done above
            AiWordProEngine::applyAdvancedEditsToWorkDir(workDir, dom, otherEdits, renderCtx.landscape, renderBlocksCb, advStats);
        } else {
            applyReplacementsToDom(dom, rules, trackChangesMode);
            applyReplacementsToDom(dom, trackedRules, true);
            // W3-14: Support stamp/table cell edits inside header*.xml / footer*.xml
            const QString rootTag = dom.documentElement().tagName();
            const bool isHdr = rootTag.endsWith(QLatin1String("hdr"));
            const bool isFtr = rootTag.endsWith(QLatin1String("ftr"));
            if (isHdr || isFtr) {
                const QJsonValue editCellsVal = args.value(QStringLiteral("edit_table_cells"));
                QJsonArray editCells;
                if (editCellsVal.isArray()) editCells = editCellsVal.toArray();
                else if (editCellsVal.isObject()) editCells.append(editCellsVal);
                if (!editCells.isEmpty()) {
                    const QString basePart = relXml.mid(QStringLiteral("word/").size());
                    const QList<QDomElement> hfTbls = AiWordProEngine::collectIndexedTables(dom.documentElement());
                    int opNo = -1;
                    for (const QJsonValue &cv : editCells) {
                        ++opNo;
                        const QJsonObject co = cv.toObject();
                        const QString scope = co.value(QStringLiteral("scope")).toString().trimmed().toLower();
                        const QString partTarget = co.value(QStringLiteral("part_path")).toString(
                            co.value(QStringLiteral("part")).toString()).trimmed();
                        const bool hasFtrIdx = co.contains(QStringLiteral("footer_table_index"));
                        const bool hasHdrIdx = co.contains(QStringLiteral("header_table_index"));
                        bool matchesPart = false;
                        int tIdx = co.value(QStringLiteral("table_index")).toInt(0);
                        if (!partTarget.isEmpty()) {
                            matchesPart = (partTarget.compare(relXml, Qt::CaseInsensitive) == 0 ||
                                           partTarget.compare(basePart, Qt::CaseInsensitive) == 0);
                        } else if (hasFtrIdx && isFtr) {
                            tIdx = co.value(QStringLiteral("footer_table_index")).toInt(0);
                            matchesPart = true;
                        } else if (hasHdrIdx && isHdr) {
                            tIdx = co.value(QStringLiteral("header_table_index")).toInt(0);
                            matchesPart = true;
                        } else if (scope == QLatin1String("headers_footers") ||
                                   (scope == QLatin1String("footer") && isFtr) ||
                                   (scope == QLatin1String("header") && isHdr)) {
                            matchesPart = true;
                        }
                        if (!matchesPart) continue;
                        if (tIdx < 0 || tIdx >= hfTbls.size()) continue;
                        const int row = co.value(QStringLiteral("row")).toInt(-1);
                        const int col = co.value(QStringLiteral("col")).toInt(-1);
                        if (row < 0 || col < 0) continue;
                        QDomElement tbl = hfTbls[tIdx];
                        QString val;
                        for (const char *tk : {"text", "value", "new_text", "content"}) {
                            const QString k = QLatin1String(tk);
                            if (co.contains(k)) { val = co.value(k).toVariant().toString(); break; }
                        }
                        if (AiWordProEngine::setTableCellText(dom, tbl, row, col, val)) {
                            advStats.cellsEdited++;
                            headerCellsDone.insert(opNo);
                        }
                    }
                }
            }
        }

        if (dom.toByteArray(-1) == before) continue; // a part without changes keeps its bytes
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(AiWordXml::xmlBytes(dom));
            f.close();
        }
    }
    {
        const QJsonValue v = args.value(QStringLiteral("edit_table_cells"));
        const QJsonArray cells = v.isArray() ? v.toArray() : (v.isObject() ? QJsonArray{v} : QJsonArray());
        for (int k = 0; k < cells.size(); ++k) {
            const QJsonObject co = cells.at(k).toObject();
            const QString part = co.value(QStringLiteral("part_path")).toString(co.value(QStringLiteral("part")).toString()).toLower();
            const QString scope = co.value(QStringLiteral("scope")).toString().trimmed().toLower();
            const bool inHeader = scope == QLatin1String("headers_footers") || scope == QLatin1String("header") || scope == QLatin1String("footer") || co.contains(QStringLiteral("footer_table_index")) ||
                                  co.contains(QStringLiteral("header_table_index")) || part.contains(QStringLiteral("header")) || part.contains(QStringLiteral("footer"));
            if (inHeader && !headerCellsDone.contains(k)) {
                advStats.warnings.append(QStringLiteral("edit_table_cells: в колонтитулах нет ячейки, указанной в операции %1 (строка %2, столбец %3); она не изменена.").arg(k + 1).arg(co.value(QStringLiteral("row")).toInt(-1)).arg(co.value(QStringLiteral("col")).toInt(-1)));
            }
        }
        if (advStats.trackedChangesApplied > 0) AiWordProEngine::enableTrackRevisionsInSettings(workDir);
        QStringList notFound = rules.notFound() + trackedRules.notFound();
        if (!notFound.isEmpty() && replacedCount + advStats.trackedChangesApplied > 0) {
            bool written = false; // text as read_document_content shows it, not as it is typed
            static const QRegularExpression shown(QStringLiteral("[⁰¹²³⁴⁵⁶⁷⁸⁹₀₁₂₃₄₅₆₇₈₉]|\\^\\{|_\\{|\\[сноска|\\[надпись"));
            for (QString &s : notFound) { written = written || s.contains(shown); s = s.left(80); }
            advStats.warnings.append(QStringLiteral("Не найдено в документе и не заменено: «%1».").arg(notFound.join(QStringLiteral("», «"))) +
                                     (written ? QStringLiteral(" Степени, индексы, сноски и надписи стоят в документе отдельно от строки: ищите текст до или после них.") : QString()));
        }
        if (crossingMatches > 0) {
            advStats.warnings.append(QStringLiteral("Не заменено совпадений: %1. Искомый текст проходит через поле, рисунок, знак сноски или формулу; замените части до и после них отдельно.").arg(crossingMatches));
        }
        if (!boundControls.isEmpty()) {
            advStats.warnings.append(QStringLiteral("Текст заменён в элементах управления, связанных с данными документа (%1): Word при открытии возьмёт значение из этих данных, и замена может пропасть. Меняйте само свойство через doc_properties или вручную.").arg(boundControls.join(QStringLiteral(", "))));
        }
        const int plain = rowsAdded + paragraphsAdded + renderCtx.blocksRendered + advStats.cellsEdited + advStats.tableRowsInserted + advStats.tableRowsDeleted + advStats.tablesReplaced +
                          advStats.sectionsReplaced + advStats.insertionsApplied + advStats.elementsDeleted + advStats.textRunsFormatted + advStats.paragraphsFormatted + advStats.tablesFormatted + advStats.pageSetupUpdated;
        if (trackChangesMode && plain > 0) {
            advStats.warnings.append(QStringLiteral("В режиме исправлений записаны только замены текста. Ячейки, строки таблиц, вставленные и удалённые блоки и оформление изменены сразу, без отметки исправлений."));
        }
    }

    if (!renderCtx.images.isEmpty()) {
        WordOoxml::injectMediaAndRelsIntoWorkDir(workDir, renderCtx.images);
    }
    if (!renderCtx.hyperlinks.isEmpty()) {
        WordOoxml::injectHyperlinksIntoWorkDir(workDir, renderCtx.hyperlinks);
    }

    const int totalWordChanges = replacedCount + paragraphsAdded + rowsAdded + renderCtx.blocksRendered +
        renderCtx.tablesRendered + renderCtx.imagesEmbedded + (replaceBodyKeepFrame ? 1 : 0) +
        advStats.cellsEdited + advStats.tableRowsInserted + advStats.tableRowsDeleted +
        advStats.tablesReplaced + advStats.sectionsReplaced + advStats.insertionsApplied +
        advStats.elementsDeleted + advStats.docPropertiesUpdated + advStats.commentsAdded +
        advStats.trackedChangesApplied + advStats.textRunsFormatted + advStats.paragraphsFormatted +
        advStats.tablesFormatted + advStats.pageSetupUpdated;

    QStringList allWarnings = renderCtx.warnings + advStats.warnings;
    if (ommlSkippedMatches > 0) {
        allWarnings.append(
            QStringLiteral("Пропущены совпадения внутри защищённых формул OMML (m:oMath): %1 (%2 совп.). Границы защиты OMML не ослаблялись.")
                .arg(skippedOmmlKeys.join(QStringLiteral(", ")))
                .arg(ommlSkippedMatches));
    }

    auto buildZeroChangesWarning = [&]() -> QString {
        auto hasNonEmptyArrArg = [&](const char *k) {
            const QJsonValue v = args.value(QLatin1String(k));
            return (v.isArray() && !v.toArray().isEmpty()) || (v.isObject() && !v.toObject().isEmpty());
        };
        const bool anyWordEditOpsProvided =
            !args.value("replacements").toObject().isEmpty() ||
            !args.value("tracked_replacements").toObject().isEmpty() ||
            hasNonEmptyArrArg("comments") ||
            hasNonEmptyArrArg("edit_table_cells") ||
            hasNonEmptyArrArg("insert_table_rows") ||
            hasNonEmptyArrArg("delete_table_rows") ||
            hasNonEmptyArrArg("replace_table") ||
            hasNonEmptyArrArg("replace_section") ||
            hasNonEmptyArrArg("insert_blocks_at") ||
            !args.value("delete_elements").toObject().isEmpty() ||
            !args.value("doc_properties").toObject().isEmpty() ||
            replaceBodyKeepFrame ||
            hasNonEmptyArrArg("pages") ||
            hasNonEmptyArrArg("blocks") ||
            hasNonEmptyArrArg("append_blocks") ||
            hasNonEmptyArrArg("append_paragraphs") ||
            hasNonEmptyArrArg("append_table_rows") ||
            hasNonEmptyArrArg("format_text") ||
            hasNonEmptyArrArg("format_paragraphs") ||
            hasNonEmptyArrArg("format_table") ||
            !args.value(QStringLiteral("page_setup")).toObject().isEmpty() ||
            !args.value(QStringLiteral("headers_footers")).toObject().isEmpty();
        if (!anyWordEditOpsProvided) {
            return QStringLiteral(
                "ВНИМАНИЕ: в edit_word_document/review_word_document НЕ передан ни один параметр изменений "
                "(replacements, comments, edit_table_cells, insert_table_rows, replace_section и т.д.)! "
                "Если шлюз провайдера вырезает вложенные массивы (comments / edit_table_cells) — передайте их "
                "одной JSON-строкой в параметре spec_json, напр.: "
                "spec_json: '{\"comments\":[{\"paragraph_match\":\"2. Основной раздел\",\"text\":\"...\"}],\"edit_table_cells\":[{\"table_index\":1,\"row\":0,\"col\":2,\"text\":\"...\"}]}'.");
        }
        if (!allWarnings.isEmpty()) {
            return QStringLiteral(
                "ВНИМАНИЕ: в документе Word выполнено 0 фактических изменений! Причина: %1 "
                "НЕ сообщайте пользователю об успешной правке — исправьте параметры и повторите.")
                .arg(allWarnings.join(QStringLiteral(" ")));
        }
        return QStringLiteral(
            "ВНИМАНИЕ: в документе Word выполнено 0 фактических изменений! Ни один искомый текст/ячейка/заголовок не совпал. "
            "НЕ сообщайте пользователю об успешной правке — проверьте точное содержимое через inspect_word_structure или read_document_content.");
    };

    // No-op safeguard: do NOT pack/write output_path, do NOT export PDF, do NOT upload or stage for review
    // when zero effective changes were applied (including OMML-only matches or identical old/new text).
    if (totalWordChanges == 0) {
        cleanupTemps();
        const QString zeroWarn = buildZeroChangesWarning();
        allWarnings.append(zeroWarn);
        QJsonObject res{
            {"replacements_applied", replacedCount},
            {"paragraphs_added", paragraphsAdded},
            {"table_rows_added", rowsAdded},
            {"blocks_added", renderCtx.blocksRendered},
            {"tables_added", renderCtx.tablesRendered},
            {"images_embedded", renderCtx.imagesEmbedded},
            {"body_replaced_keep_frame", false},
            {"edited", false},
            {"saved", false},
            {"no_effective_changes", true},
            {"warning", zeroWarn},
            {"warnings", QJsonArray::fromStringList(allWarnings)}
        };
        if (ommlSkippedMatches > 0) {
            res.insert("omml_skipped_matches", ommlSkippedMatches);
            res.insert("skipped_omml_keys", QJsonArray::fromStringList(skippedOmmlKeys));
        }
        return makeOk(res);
    }

    if (AiToolCancellation::isCancelled()) {
        cleanupTemps();
        return makeError(QStringLiteral("Редактирование .docx остановлено пользователем."));
    }

    const QString packedDocxPath = wantLegacyDocOut
        ? (defaultTempDir() + QString("edited_tmp_%1.docx").arg(uid))
        : outPath;

    // Pack to a temp sibling file first and replace atomically so existing targets survive failures/cancellation
    const QFileInfo docxTargetInfo(packedDocxPath);
    QDir().mkpath(docxTargetInfo.absolutePath());
    const QString stagedDocxPath = docxTargetInfo.absolutePath() + QStringLiteral("/.aicore_tmp_%1.docx").arg(uid);
    auto removeStagedDocx = [&]() {
        if (QFileInfo::exists(stagedDocxPath)) QFile::remove(stagedDocxPath);
    };

    if (mainRenamed) renameWordMainPart(workDir, QStringLiteral("word/document.xml"), mainPart);
    const bool packed = packDirToStoreZip(workDir, stagedDocxPath);
    cleanupTemps();

    if (!packed) {
        removeStagedDocx();
        return makeError(QString("Не удалось собрать отредактированный .docx: %1").arg(packedDocxPath));
    }

    if (AiToolCancellation::isCancelled()) {
        removeStagedDocx();
        return makeError(QStringLiteral("Редактирование .docx остановлено пользователем перед публикацией."));
    }

    QString createdBackupPath;
    if (QFileInfo::exists(packedDocxPath)) {
        if (inPlaceAllowed) {
            QString bErr;
            const QString bkDir = QDir(defaultTempDir()).filePath(QStringLiteral(".aicore_backups"));
            createdBackupPath = AiFileBoundaryPolicy::createBackupCopy(packedDocxPath, bkDir, &bErr);
            if (createdBackupPath.isEmpty()) {
                removeStagedDocx();
                return makeError(bErr.isEmpty() ? QStringLiteral("Не удалось создать резервную копию .docx перед заменой.") : bErr);
            }
        }
        QString mvErr;
        if (!AiFileBoundaryPolicy::atomicReplaceFile(stagedDocxPath, packedDocxPath, true, &mvErr)) {
            removeStagedDocx();
            return makeError(mvErr.isEmpty()
                                 ? QStringLiteral("Не удалось безопасно заменить существующий .docx: %1").arg(packedDocxPath)
                                 : mvErr);
        }
    } else if (!AiFileBoundaryPolicy::atomicReplaceFile(stagedDocxPath, packedDocxPath, true)) {
        removeStagedDocx();
        return makeError(QStringLiteral("Не удалось опубликовать отредактированный .docx: %1").arg(packedDocxPath));
    }

    bool savedBackAsLegacy = false;
    if (wantLegacyDocOut) {
        QString backErr;
#ifdef Q_OS_WIN
        if (convertLegacyOfficeViaCom(packedDocxPath, outPath, false, &backErr, 0)) {
            QFile::remove(packedDocxPath);
            savedBackAsLegacy = true;
        }
#endif
        if (!savedBackAsLegacy) {
            // Fallback: keep edited .docx under a unique operation-owned name if saving back to .doc failed
            const QString fallbackDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, defaultTempDir());
            outPath = fallbackDir + QStringLiteral("%1_%2.docx").arg(baseName, uid);
            QFile::rename(packedDocxPath, outPath);
        }
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"replacements_applied", replacedCount},
        {"paragraphs_added", paragraphsAdded},
        {"table_rows_added", rowsAdded},
        {"blocks_added", renderCtx.blocksRendered},
        {"tables_added", renderCtx.tablesRendered},
        {"images_embedded", renderCtx.imagesEmbedded},
        {"body_replaced_keep_frame", replaceBodyKeepFrame},
        {"edited", true},
        {"saved", true},
        {"no_effective_changes", false}
    };
    if (!createdBackupPath.isEmpty()) {
        res.insert("backup_path", createdBackupPath);
        res.insert("in_place_updated", true);
    }
    if (advStats.cellsEdited > 0) res.insert("cells_edited", advStats.cellsEdited);
    if (advStats.tableRowsInserted > 0) res.insert("table_rows_inserted", advStats.tableRowsInserted);
    if (advStats.tableRowsDeleted > 0) res.insert("table_rows_deleted", advStats.tableRowsDeleted);
    if (advStats.tablesReplaced > 0) res.insert("tables_replaced", advStats.tablesReplaced);
    if (advStats.sectionsReplaced > 0) res.insert("sections_replaced", advStats.sectionsReplaced);
    if (advStats.insertionsApplied > 0) res.insert("insertions_applied", advStats.insertionsApplied);
    if (advStats.elementsDeleted > 0) res.insert("elements_deleted", advStats.elementsDeleted);
    if (advStats.docPropertiesUpdated > 0) res.insert("doc_properties_updated", advStats.docPropertiesUpdated);
    if (advStats.commentsAdded > 0) res.insert("comments_added", advStats.commentsAdded);
    if (advStats.trackedChangesApplied > 0) res.insert("tracked_changes_applied", advStats.trackedChangesApplied);
    if (advStats.textRunsFormatted > 0) res.insert("text_runs_formatted", advStats.textRunsFormatted);
    if (advStats.paragraphsFormatted > 0) res.insert("paragraphs_formatted", advStats.paragraphsFormatted);
    if (advStats.tablesFormatted > 0) res.insert("tables_formatted", advStats.tablesFormatted);
    if (advStats.pageSetupUpdated > 0) res.insert("page_setup_updated", advStats.pageSetupUpdated);
    if (ommlSkippedMatches > 0) {
        res.insert("omml_skipped_matches", ommlSkippedMatches);
        res.insert("skipped_omml_keys", QJsonArray::fromStringList(skippedOmmlKeys));
    }

    if (!allWarnings.isEmpty()) {
        res.insert("warning", allWarnings.join(QStringLiteral(" ")));
        res.insert("warnings", QJsonArray::fromStringList(allWarnings));
    }
    if (convertedFromLegacy) {
        res.insert("source_legacy_format", origExt);
        res.insert("saved_in_legacy_format", savedBackAsLegacy);
    }

    if (args.value("also_export_pdf").toBool(false)) {
        const QJsonObject pdfRes = convertToPdf(QJsonObject{
            {"file_path", outPath},
            {"preview_pages", args.value("preview_pages").toInt(0)}
        });
        if (pdfRes.value("ok").toBool()) {
            const QJsonObject pr = pdfRes.value("result").toObject();
            res.insert("pdf_output_path", pr.value("output_path"));
            res.insert("pdf_page_count", pr.value("page_count"));
            if (pr.contains("_vision_images")) res.insert("_vision_images", pr.value("_vision_images"));
        } else {
            res.insert("pdf_export_warning", pdfRes.value("error").toString());
        }
    }

    // Optional immediate upload (in Plan Mode _no_db_upload=true blocks any direct DB mutation!)
    if (!AiPrivacyShield::isLocalPilotProfile() && !args.value(QStringLiteral("_no_db_upload")).toBool(false)) {
        if (args.value("save_as_new_version").toBool(false) && plotId > 0) {
            const bool createNewDocVer = args.value("create_new_version").toBool(true);
            if (createNewDocVer) {
                const QString comment = !args.value("version_comment").toString().trimmed().isEmpty()
                    ? args.value("version_comment").toString().trimmed()
                    : args.value("comment").toString().trimmed();
                const QJsonObject up = createDocumentNewVersion(
                    plotId, outPath,
                    args.value("version_int").toString().trimmed(),
                    args.value("version_ext").toString().trimmed(),
                    comment);
                for (auto it = up.constBegin(); it != up.constEnd(); ++it) res.insert(it.key(), it.value());
            } else {
                QString updErr;
                const bool ok = AiHostRegistry::host()->updateCurrentDocumentFile(plotId, outPath, &updErr);
                res.insert("uploaded", ok);
                if (!ok && !updErr.isEmpty()) {
                    res.insert("upload_error", updErr);
                } else if (ok) {
                    res.insert("mode", QStringLiteral("update_current_version_file"));
                    res.insert("updated_plot_id", plotId);
                }
            }
        } else if (args.value("target_project_id").toInt(0) > 0) {
            QJsonObject uploadArgs = args;
            uploadArgs.insert("project_id", args.value("target_project_id").toInt());
            const QJsonObject up = uploadAndApplyMetadata(outPath, uploadArgs);
            for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
                res.insert(it.key(), it.value());
            }
        }
    }

    return makeOk(res);
}

QJsonObject AiCadOfficeEngine::editExcelDocument(const QJsonObject &args)
{
    const int plotId = args.value("plot_id").toInt(0);
    QString srcPath = args.value("file_path").toString().trimmed();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QString downloadedSrc;
    QString convertedSrcXlsx;
    QString origExt = QStringLiteral("xlsx");
    QString baseName = QString("excel_edited_%1").arg(uid);
    if (plotId > 0) {
        auto *host = AiHostRegistry::host();
        AiHostDocumentInfo docInfo;
        if (host->getDocumentInfo(plotId, docInfo)) {
            QString e = docInfo.extension.trimmed().toLower();
            while (e.startsWith('.')) e.remove(0, 1);
            if (!e.isEmpty()) origExt = e;
        }
        downloadedSrc = defaultTempDir() + QString("src_%1_%2.%3").arg(uid).arg(plotId).arg(origExt);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, downloadedSrc, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QString("Не удалось скачать Excel-документ #%1.").arg(plotId) : dlErr);
        }
        srcPath = downloadedSrc;
        baseName = QString("excel_%1_edited_%2").arg(plotId).arg(uid);
    } else if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) {
        return makeError("Укажите существующий plot_id или file_path (.xlsx / .xls).");
    } else {
        origExt = QFileInfo(srcPath).suffix().toLower();
        const QString hint = args.value("_base_name_hint").toString().trimmed();
        baseName = (hint.isEmpty() ? QFileInfo(srcPath).completeBaseName() : hint) + "_edited_" + uid;
    }

    auto cleanupTemps = [&]() {
        if (!downloadedSrc.isEmpty()) QFile::remove(downloadedSrc);
        if (!convertedSrcXlsx.isEmpty()) QFile::remove(convertedSrcXlsx);
    };

    QByteArray magic;
    {
        QFile mf(srcPath);
        if (mf.open(QIODevice::ReadOnly)) {
            magic = mf.read(16);
            mf.close();
        }
    }
    static const unsigned char kOleMagic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    const bool isZipMagic = magic.startsWith("PK\x03\x04");
    const bool isOleMagic = magic.size() >= 8 && memcmp(magic.constData(), kOleMagic, 8) == 0;

    bool convertedFromLegacy = false;
    QString editableXlsxPath = srcPath;
    if (!isZipMagic) {
        if (isOleMagic || origExt == "xls") {
            QString comErr;
#ifdef Q_OS_WIN
            convertedSrcXlsx = defaultTempDir() + QString("edit_conv_%1.xlsx").arg(uid);
            if (convertLegacyOfficeViaCom(srcPath, convertedSrcXlsx, true, &comErr, 51)) {
                editableXlsxPath = convertedSrcXlsx;
                convertedFromLegacy = true;
            }
#endif
            if (!convertedFromLegacy) {
                cleanupTemps();
                return makeError(QStringLiteral("Документ имеет старый формат .%1, а для его редактирования требуется конвертация через Microsoft Excel COM (%2).")
                                     .arg(origExt, comErr.isEmpty() ? QStringLiteral("Excel COM недоступен") : comErr));
            }
        } else {
            cleanupTemps();
            return makeError(QStringLiteral("Файл не является таблицей Excel (.xlsx/.xls): расширение .%1, размер %2 байт.")
                                 .arg(origExt).arg(QFileInfo(srcPath).size()));
        }
    }

    const bool inPlaceAllowed = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false);
    auto canInPlaceExcel = [&]() -> bool {
        if (!inPlaceAllowed || plotId > 0 || convertedFromLegacy || srcPath.trimmed().isEmpty()) {
            return false;
        }
        const QJsonArray wRootsArr = args.value(QStringLiteral("_allowed_write_roots")).toArray();
        if (wRootsArr.isEmpty()) return true;
        QStringList roots;
        for (const QJsonValue &v : wRootsArr) {
            if (v.isString() && !v.toString().trimmed().isEmpty()) roots.append(v.toString());
        }
        const QString srcCanon = AiFileBoundaryPolicy::resolveCanonicalPath(srcPath, false);
        return !srcCanon.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(srcCanon, roots);
    };

    QString outPath = args.value("output_path").toString().trimmed();
    // Excel does not open a workbook whose extension contradicts its kind (macros, template).
    static const QStringList openXmlKinds = {QStringLiteral("xlsm"), QStringLiteral("xltx"), QStringLiteral("xltm")};
    const QString resultExt = openXmlKinds.contains(origExt) ? origExt : QStringLiteral("xlsx");
    if (!outPath.isEmpty() && resultExt != QLatin1String("xlsx") && QFileInfo(outPath).suffix().toLower() != resultExt) {
        cleanupTemps();
        return makeError(QStringLiteral("Исходная книга имеет вид .%1; укажите output_path с тем же расширением.").arg(resultExt));
    }
    const bool wantLegacyXlsOut = convertedFromLegacy && origExt == "xls" &&
                                  (outPath.isEmpty() || outPath.endsWith(QStringLiteral(".xls"), Qt::CaseInsensitive));
    if (outPath.isEmpty()) {
        if (canInPlaceExcel() && !wantLegacyXlsOut) {
            outPath = srcPath;
        } else {
            const QString defaultOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, defaultTempDir());
            outPath = defaultOutDir + QStringLiteral("%1_%2%3")
                          .arg(baseName, uid, wantLegacyXlsOut ? QStringLiteral(".xls") : QLatin1Char('.') + resultExt);
        }
    }

    AiOoxmlWorkDir workTempDir(QStringLiteral("edit_xlsx"));
    if (!workTempDir.isValid()) {
        cleanupTemps();
        return makeError(QStringLiteral("Не удалось создать временный каталог для редактирования .xlsx."));
    }
    const QString workDir = workTempDir.path();
    QString err;
    if (!extractZipToDir(editableXlsxPath, workDir, &err)) {
        cleanupTemps();
        return makeError(err);
    }
    if (AiToolCancellation::isCancelled()) {
        cleanupTemps();
        return makeError(QStringLiteral("Редактирование .xlsx остановлено пользователем."));
    }

    // Pre-flight validation of structural reference transformations BEFORE mutating or writing any file (XLS-02)
    AiExcelStructuralRefPlan structPlan;
    QString structPlanErr;
    if (!AiExcelStructuralRefPlan::buildAndValidateFromArgs(workDir, args, structPlan, &structPlanErr)) {
        cleanupTemps();
        return makeError(structPlanErr);
    }

    AiExcelProEngine::ExcelEditStats excelStats;
    AiExcelProEngine::applyAdvancedEditsToWorkDir(workDir, args, excelStats);
    const int replacedCount = excelStats.replacementsApplied;

    const QString packedXlsxPath = wantLegacyXlsOut
        ? (defaultTempDir() + QString("edited_tmp_%1.xlsx").arg(uid))
        : outPath;

    if (AiToolCancellation::isCancelled()) {
        cleanupTemps();
        return makeError(QStringLiteral("Редактирование .xlsx остановлено пользователем."));
    }

    // Pack to a temporary sibling file and verify OOXML integrity BEFORE publishing to outPath,
    // protecting any pre-existing target file on failure or cancellation.
    const QFileInfo targetInfo(packedXlsxPath);
    QDir().mkpath(targetInfo.absolutePath());
    const QString stagedPackPath = targetInfo.absolutePath() + QStringLiteral("/.aicore_tmp_%1.xlsx").arg(uid);
    auto removeStagedPack = [&]() {
        if (QFileInfo::exists(stagedPackPath)) QFile::remove(stagedPackPath);
    };

    const bool packed = packDirToStoreZip(workDir, stagedPackPath);
    cleanupTemps();

    if (!packed) {
        removeStagedPack();
        return makeError(QString("Не удалось собрать отредактированный .xlsx: %1").arg(packedXlsxPath));
    }

    {
        AiOoxmlPackage verifyPkg;
        QString verifyErr;
        if (!verifyPkg.open(stagedPackPath, AiOoxmlArchive::effectiveDefaultLimits(), &verifyErr) ||
            !verifyPkg.hasPart(QStringLiteral("xl/workbook.xml"))) {
            removeStagedPack();
            return makeError(QStringLiteral("Проверка собранного .xlsx после правки не пройдена: %1")
                                 .arg(verifyErr.isEmpty() ? QStringLiteral("отсутствует xl/workbook.xml") : verifyErr));
        }
        if (verifyPkg.audit().hasDigitalSignatures) {
            excelStats.warnings.append(QStringLiteral("Книга была подписана; после правки цифровая подпись недействительна."));
        }
    }

    // W3-14: Automatically compute and embed cached <v> values for all supported formulas (no Excel needed)
    {
        const QString recalcPath = stagedPackPath + QStringLiteral(".recalc");
        AiExcelTargetedEditRequest rReq;
        rReq.sourcePath = stagedPackPath;
        rReq.outputPath = recalcPath;
        rReq.overwriteDest = true;
        rReq.updateComputedCaches = true;
        rReq.changedAddresses = excelStats.changedAddresses;
        rReq.recalculateAll = excelStats.cellsMoved;
        rReq.allowDropSignatures = true;
        AiExcelTargetedEditResult rRes;
        if (AiExcelFormulaEvaluator::applyTargetedEdits(rReq, rRes) && rRes.ok && QFileInfo::exists(recalcPath)) {
            QFile::remove(stagedPackPath);
            QFile::rename(recalcPath, stagedPackPath);
            excelStats.warnings.append(rRes.warnings);
            if (rRes.dependentCellsRequiringExternalRecalc > 0) {
                excelStats.warnings.append(QStringLiteral("Формул, которые пересчитает только Excel при открытии файла: %1. До этого их значения пусты.")
                                               .arg(rRes.dependentCellsRequiringExternalRecalc));
            }
        } else {
            if (QFileInfo::exists(recalcPath)) QFile::remove(recalcPath);
            removeStagedPack();
            return makeError(QStringLiteral("Файл не изменён: %1").arg(rRes.error.isEmpty() ? QStringLiteral("не удалось пересчитать формулы.") : rRes.error));
        }
    }

    if (AiToolCancellation::isCancelled()) {
        removeStagedPack();
        return makeError(QStringLiteral("Редактирование .xlsx остановлено пользователем перед публикацией."));
    }

    const int totalExcelChanges = replacedCount + excelStats.cellsEdited + excelStats.rowsInserted + excelStats.rowsDeleted;
    if (totalExcelChanges == 0 && (inPlaceAllowed || QFileInfo::exists(packedXlsxPath))) {
        removeStagedPack();
        QJsonObject noOpRes{
            {"output_path", QString()},
            {"replacements_applied", 0},
            {"cells_edited", 0},
            {"rows_inserted", 0},
            {"rows_deleted", 0},
            {"edited", false},
            {"saved", false},
            {"no_effective_changes", true}
        };
        QStringList allExcelWarnings = excelStats.warnings;
        const QString zeroWarn = !allExcelWarnings.isEmpty()
            ? QStringLiteral("В книге Excel выполнено 0 фактических изменений (%1). Исходный файл не изменён.")
                  .arg(allExcelWarnings.join(QStringLiteral(" ")))
            : QStringLiteral("В книге Excel выполнено 0 фактических изменений. Исходный файл не изменён.");
        noOpRes.insert("warning", zeroWarn);
        allExcelWarnings.append(zeroWarn);
        QJsonArray wArr;
        for (const QString &w : allExcelWarnings) wArr.append(w);
        noOpRes.insert("warnings", wArr);
        return makeOk(noOpRes);
    }

    // Atomic replacement into packedXlsxPath with rollback backup in transactional in-place mode
    QString createdExcelBackup;
    if (QFileInfo::exists(packedXlsxPath)) {
        if (inPlaceAllowed) {
            QString bErr;
            const QString bkDir = QDir(defaultTempDir()).filePath(QStringLiteral(".aicore_backups"));
            createdExcelBackup = AiFileBoundaryPolicy::createBackupCopy(packedXlsxPath, bkDir, &bErr);
            if (createdExcelBackup.isEmpty()) {
                removeStagedPack();
                return makeError(bErr.isEmpty() ? QStringLiteral("Не удалось создать резервную копию .xlsx перед заменой.") : bErr);
            }
        }
        QString mvErr;
        if (!AiFileBoundaryPolicy::atomicReplaceFile(stagedPackPath, packedXlsxPath, true, &mvErr)) {
            removeStagedPack();
            return makeError(mvErr.isEmpty()
                                 ? QStringLiteral("Не удалось безопасно заменить существующий файл: %1").arg(packedXlsxPath)
                                 : mvErr);
        }
    } else if (!AiFileBoundaryPolicy::atomicReplaceFile(stagedPackPath, packedXlsxPath, true)) {
        removeStagedPack();
        return makeError(QStringLiteral("Не удалось опубликовать отредактированный .xlsx: %1").arg(packedXlsxPath));
    }

    bool savedBackAsLegacy = false;
    if (wantLegacyXlsOut) {
        QString backErr;
#ifdef Q_OS_WIN
        if (convertLegacyOfficeViaCom(packedXlsxPath, outPath, true, &backErr, 56)) {
            QFile::remove(packedXlsxPath);
            savedBackAsLegacy = true;
        }
#endif
        if (!savedBackAsLegacy) {
            const QString fallbackDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, defaultTempDir());
            outPath = fallbackDir + QStringLiteral("%1_%2.xlsx").arg(baseName, uid);
            QFile::rename(packedXlsxPath, outPath);
        }
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"replacements_applied", replacedCount},
        {"cells_edited", excelStats.cellsEdited},
        {"rows_inserted", excelStats.rowsInserted},
        {"rows_deleted", excelStats.rowsDeleted},
        {"edited", true},
        {"saved", true},
        {"no_effective_changes", totalExcelChanges == 0}
    };
    if (!createdExcelBackup.isEmpty()) {
        res.insert("backup_path", createdExcelBackup);
        res.insert("in_place_updated", true);
    }
    if (!excelStats.editedSheets.isEmpty()) {
        QJsonArray esArr;
        for (const QString &sn : excelStats.editedSheets) esArr.append(sn);
        res.insert("edited_sheets", esArr);
    }
    QStringList allExcelWarnings = excelStats.warnings;
    if (totalExcelChanges == 0) {
        res.insert("no_effective_changes", true);
        const bool anyEditOpsProvided =
            !args.value("edit_cells").toArray().isEmpty() || args.value("edit_cells").isObject() ||
            !args.value("replacements").toObject().isEmpty() ||
            !args.value("insert_rows").toArray().isEmpty() || args.value("insert_rows").isObject() ||
            !args.value("delete_rows").toArray().isEmpty() || args.value("delete_rows").isObject() ||
            !args.value("append_rows").toArray().isEmpty() || args.value("append_rows").isObject();
        QString zeroWarn;
        if (!anyEditOpsProvided) {
            zeroWarn = QStringLiteral(
                "ВНИМАНИЕ: в edit_excel_document НЕ передан ни один параметр изменений (edit_cells, replacements, insert_rows, delete_rows)! "
                "Передайте edit_cells: [{\"sheet\":\"ИмяЛиста\",\"cell\":\"C3\",\"value\":50}] или insert_rows: [{\"sheet\":\"ИмяЛиста\",\"before_row\":5,\"rows\":[[\"...\"]]}].");
        } else if (!excelStats.warnings.isEmpty()) {
            zeroWarn = QStringLiteral(
                "ВНИМАНИЕ: в книге Excel выполнено 0 фактических изменений! Причина: %1 "
                "НЕ сообщайте пользователю об успешной правке — исправьте параметры вызова и повторите.")
                .arg(excelStats.warnings.join(QStringLiteral(" ")));
        } else {
            zeroWarn = QStringLiteral(
                "ВНИМАНИЕ: в книге Excel выполнено 0 фактических изменений! Ни один искомый текст/лист/ячейка не совпали. "
                "НЕ сообщайте пользователю об успешной правке — проверьте точные имена листов и ячеек через inspect_excel_structure.");
        }
        res.insert("warning", zeroWarn);
        allExcelWarnings.append(zeroWarn);
    }
    if (!allExcelWarnings.isEmpty()) {
        QJsonArray wArr;
        for (const QString &w : allExcelWarnings) wArr.append(w);
        res.insert("warnings", wArr);
    }
    if (convertedFromLegacy) {
        res.insert("source_legacy_format", origExt);
        res.insert("saved_in_legacy_format", savedBackAsLegacy);
    }

    if (!AiPrivacyShield::isLocalPilotProfile() && !args.value(QStringLiteral("_no_db_upload")).toBool(false)) {
        if (args.value("save_as_new_version").toBool(false) && plotId > 0) {
            const bool createNewDocVer = args.value("create_new_version").toBool(true);
            if (createNewDocVer) {
                const QString comment = !args.value("version_comment").toString().trimmed().isEmpty()
                    ? args.value("version_comment").toString().trimmed()
                    : args.value("comment").toString().trimmed();
                const QJsonObject up = createDocumentNewVersion(
                    plotId, outPath,
                    args.value("version_int").toString().trimmed(),
                    args.value("version_ext").toString().trimmed(),
                    comment);
                for (auto it = up.constBegin(); it != up.constEnd(); ++it) res.insert(it.key(), it.value());
            } else {
                QString updErr;
                const bool ok = AiHostRegistry::host()->updateCurrentDocumentFile(plotId, outPath, &updErr);
                res.insert("uploaded", ok);
                if (!ok && !updErr.isEmpty()) {
                    res.insert("upload_error", updErr);
                } else if (ok) {
                    res.insert("mode", QStringLiteral("update_current_version_file"));
                    res.insert("updated_plot_id", plotId);
                }
            }
        } else if (args.value("target_project_id").toInt(0) > 0) {
            QJsonObject uploadArgs = args;
            uploadArgs.insert("project_id", args.value("target_project_id").toInt());
            const QJsonObject up = uploadAndApplyMetadata(outPath, uploadArgs);
            for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
                res.insert(it.key(), it.value());
            }
        }
    }

    return makeOk(res);
}

QString AiCadOfficeEngine::findAcCoreConsole(const QString &overridePath)
{
    return AiDwgEngine::findAcCoreConsole(overridePath);
}

bool AiCadOfficeEngine::convertOfficeToFile(const QString &srcPath, const QString &dstPath, bool isExcel,
                                            int targetFormat, bool updateFields, QString *errOut)
{
#ifdef Q_OS_WIN
    return convertLegacyOfficeViaCom(srcPath, dstPath, isExcel, errOut, targetFormat, updateFields);
#else
    Q_UNUSED(isExcel);
    Q_UNUSED(targetFormat);
    Q_UNUSED(updateFields);
    return convertOfficeToPdfViaLibreOffice(srcPath, dstPath, errOut);
#endif
}

QJsonObject AiCadOfficeEngine::convertToPdf(const QJsonObject &args)
{
    const int plotId = args.value("plot_id").toInt(0);
    const int reportedPlotId = args.value("_orig_plot_id").toInt(plotId);
    QString srcPath = args.value("file_path").toString().trimmed();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QString downloadedTmp;
    auto cleanup = [&]() {
        if (!downloadedTmp.isEmpty()) QFile::remove(downloadedTmp);
    };

    QString baseName;
    if (srcPath.isEmpty() && plotId > 0) {
        auto *host = AiHostRegistry::host();
        QString ext = QStringLiteral("docx");
        AiHostDocumentInfo docInfo;
        if (host->getDocumentInfo(plotId, docInfo)) {
            QString e = docInfo.extension.trimmed().toLower();
            while (e.startsWith('.')) e.remove(0, 1);
            if (!e.isEmpty()) ext = e;
            baseName = docInfo.code.trimmed();
        }
        downloadedTmp = defaultTempDir() + QStringLiteral("pdf_src_%1_%2.%3").arg(uid).arg(plotId).arg(ext);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, downloadedTmp, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать документ #%1 для конвертации в PDF.").arg(plotId) : dlErr);
        }
        srcPath = downloadedTmp;
    }

    if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) {
        cleanup();
        return makeError(QStringLiteral("Укажите существующий plot_id или file_path (.docx/.doc/.rtf/.xlsx/.xls)."));
    }

    const QString ext = QFileInfo(srcPath).suffix().toLower();
    if (baseName.isEmpty()) {
        const QString hint = args.value("_base_name_hint").toString().trimmed();
        baseName = hint.isEmpty() ? QFileInfo(srcPath).completeBaseName() : hint;
    }
    baseName.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
    if (baseName.isEmpty()) baseName = QStringLiteral("document");

    const bool isPdf = (ext == QStringLiteral("pdf"));
    const bool isExcel = (ext == QStringLiteral("xlsx") || ext == QStringLiteral("xls") ||
                          ext == QStringLiteral("xlsm") || ext == QStringLiteral("ods"));
    const bool isWord = (ext == QStringLiteral("docx") || ext == QStringLiteral("doc") ||
                         ext == QStringLiteral("docm") || ext == QStringLiteral("rtf") ||
                         ext == QStringLiteral("odt"));
    if (!isPdf && !isExcel && !isWord) {
        cleanup();
        return makeError(QStringLiteral("convert_to_pdf поддерживает Word (.docx/.doc/.rtf), Excel (.xlsx/.xls) и PDF, получено: .%1").arg(ext));
    }

    const QString defaultOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, defaultTempDir());
    AiOwnedOutputTarget outputTarget;
    QString targetErr;
    const bool inPlaceAllowed = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false);
    if (!outputTarget.prepare(QStringList{srcPath},
                              args.value("output_path").toString(),
                              defaultOutDir,
                              defaultTempDir(),
                              baseName,
                              QStringLiteral("pdf"),
                              QStringLiteral("pdf"),
                              args.value("_allow_overwrite_existing").toBool(false),
                              targetErr,
                              inPlaceAllowed)) {
        cleanup();
        return makeError(targetErr);
    }
    if (AiToolCancellation::isCancelled()) {
        cleanup();
        return makeError(QStringLiteral("Операция отменена пользователем."));
    }

    const QString stagePath = outputTarget.stagingPath();
    QString engineUsed;
    QString errCom, errLo;
    bool ok = false;
    if (isPdf) {
        ok = QFile::copy(srcPath, stagePath);
        if (ok) engineUsed = QStringLiteral("already_pdf");
    } else {
#ifdef Q_OS_WIN
        if (ext != QStringLiteral("odt") && ext != QStringLiteral("ods")) {
            const int pdfFmt = isExcel ? 57 : 17;
            ok = convertLegacyOfficeViaCom(srcPath, stagePath, isExcel, &errCom, pdfFmt, true);
            if (ok) engineUsed = isExcel ? QStringLiteral("excel_com_pdf") : QStringLiteral("word_com_pdf");
        }
#endif
        if (!ok && !AiToolCancellation::isCancelled()) {
            ok = convertOfficeToPdfViaLibreOffice(srcPath, stagePath, &errLo);
            if (ok) engineUsed = QStringLiteral("libreoffice_pdf");
        }
    }
    cleanup();

    if (AiToolCancellation::isCancelled()) {
        outputTarget.discard();
        return makeError(QStringLiteral("Операция отменена пользователем."));
    }
    if (!ok || !QFileInfo::exists(stagePath)) {
        outputTarget.discard();
        QString msg = QStringLiteral("Не удалось сконвертировать .%1 в PDF.").arg(ext);
        if (!errCom.isEmpty()) msg += QStringLiteral(" Office COM: %1.").arg(errCom);
        if (!errLo.isEmpty()) msg += QStringLiteral(" LibreOffice: %1.").arg(errLo);
        return makeError(msg);
    }

    QString outPath, commitErr;
    if (!outputTarget.commit(outPath, commitErr)) {
        return makeError(commitErr);
    }

    int pageCount = 0;
    QJsonArray visionImages;
    const int previewPages = qBound(0, args.value("preview_pages").toInt(0), 4);
    {
        QPdfDocument pdf;
        if (pdf.load(outPath) == QPdfDocument::Error::None) {
            pageCount = pdf.pageCount();
            const int toRender = qMin(pageCount, previewPages);
            for (int i = 0; i < toRender; ++i) {
                const QImage img = renderPdfPageImage(pdf, i, 1400);
                const QString dataUrl = encodeImageToJpegDataUrl(img, 1400, 80);
                if (!dataUrl.isEmpty()) {
                    visionImages.append(QJsonObject{
                        {"label", QStringLiteral("PDF предпросмотр %1 — стр. %2/%3").arg(QFileInfo(outPath).fileName()).arg(i + 1).arg(pageCount)},
                        {"mime", QStringLiteral("image/jpeg")},
                        {"data_url", dataUrl}
                    });
                }
            }
        }
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"file_size", QFileInfo(outPath).size()},
        {"page_count", pageCount},
        {"source_format", ext},
        {"engine", engineUsed},
        {"converted", true}
    };
    if (!outputTarget.backupPath().isEmpty()) {
        res.insert("backup_path", outputTarget.backupPath());
        res.insert("in_place_updated", true);
    }
    if (reportedPlotId > 0) res.insert("source_plot_id", reportedPlotId);
    if (!visionImages.isEmpty()) res.insert("_vision_images", visionImages);

    if (args.value("project_id").toInt(0) > 0 || args.value("upload_project_id").toInt(0) > 0) {
        QJsonObject upArgs = args;
        if (upArgs.value("project_id").toInt(0) <= 0) {
            upArgs.insert("project_id", upArgs.value("upload_project_id").toInt());
        }
        const QJsonObject up = uploadAndApplyMetadata(outPath, upArgs);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) res.insert(it.key(), it.value());
    }
    return makeOk(res);
}

QJsonObject AiCadOfficeEngine::createDwgDrawing(const QJsonObject &args)
{
    const QString scriptBody = args.value("lisp_or_script").toString().trimmed();
    const bool hasDeclarativeSpec = args.contains("entities") ||
                                    args.contains("spds_grid") || args.contains("grid") ||
                                    args.contains("plan_elements") || args.contains("plan") ||
                                    args.contains("schematic") ||
                                    args.contains("profile") ||
                                    args.contains("tables") || args.contains("gost_table") ||
                                    args.contains("gost_sheet") || args.contains("sheets") ||
                                    args.contains("macros");

    // Autonomous AI-first fallback: if declarative GOST/SPDS spec is passed (or lisp_or_script is omitted),
    // build the binary DWG directly via standalone AiDwgCore without requiring AutoCAD!
    const QString exe = findAcCoreConsole(args.value("accoreconsole_path").toString());
    if (scriptBody.isEmpty() || (exe.isEmpty() && hasDeclarativeSpec)) {
        if (hasDeclarativeSpec) {
            return AiDwgEngine::buildDwgDrawing(args);
        }
        return makeError("Передайте декларативную спецификацию чертежа (используйте инструмент build_dwg_drawing — работает автономно без AutoCAD) или параметр lisp_or_script.");
    }

    if (exe.isEmpty()) {
        return makeError("AutoCAD Core Console (accoreconsole.exe) на этом ПК не установлен. "
                         "Для автономного создания чертежей DWG по ГОСТ/СПДС без AutoCAD вызывайте инструмент build_dwg_drawing!");
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QString outPath = args.value("output_path").toString().trimmed();
    if (outPath.isEmpty()) {
        QString codeSlug = args.value("code").toString().trimmed();
        codeSlug.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
        while (codeSlug.contains(QStringLiteral("__"))) codeSlug.replace(QStringLiteral("__"), QStringLiteral("_"));
        const QString baseName = codeSlug.isEmpty() ? QString("Чертеж_%1").arg(uid) : codeSlug;
        outPath = tempDir + baseName + ".dwg";
    }
    QDir().mkpath(QFileInfo(outPath).absolutePath());
    // AutoCAD saves next to the target; the previous drawing is replaced only by a finished one.
    AiOwnedTempFile stagedDwg(QFileInfo(outPath).absolutePath() + QStringLiteral("/.aicore_new_%1.dwg").arg(uid), true);

    // Optional template (.dwt or .dwg from VProject plot or local path)
    QString inputFile = args.value("template_path").toString().trimmed();
    const int tplPlotId = args.value("template_plot_id").toInt(0);
    QString downloadedTpl;
    if (tplPlotId > 0) {
        downloadedTpl = tempDir + QString("tpl_%1.dwg").arg(uid);
        QString dlErr;
        if (!AiHostRegistry::host()->downloadDocumentFile(tplPlotId, downloadedTpl, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QString("Failed to download template plot %1.").arg(tplPlotId) : dlErr);
        }
        inputFile = downloadedTpl;
    }

    // Prepare script (.scr) and optional .lsp file
    const QString scrPath = tempDir + QString("create_%1.scr").arg(uid);
    QString lspPath;
    QString fullScr;

    const bool looksLikeLisp = scriptBody.startsWith('(') || scriptBody.contains("(defun") || scriptBody.contains("(command");
    if (looksLikeLisp) {
        lspPath = tempDir + QString("create_%1.lsp").arg(uid);
        QFile lf(lspPath);
        if (!lf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            return makeError("Failed to write temporary AutoLISP file.");
        }
        lf.write(scriptBody.toUtf8());
        lf.write("\n(princ)\n");
        lf.close();

        QString lspForAcad = lspPath;
        lspForAcad.replace('\\', '/');
        fullScr += QString("(load \"%1\")\n").arg(lspForAcad);
    } else {
        fullScr += scriptBody + "\n";
    }

    QString outForAcad = stagedDwg.path();
    outForAcad.replace('\\', '/');
    fullScr = QStringLiteral("FILEDIA 0\nCMDDIA 0\nEXPERT 5\nATTDIA 0\nATTREQ 0\nSECURELOAD 0\nBACKGROUNDPLOT 0\n") + fullScr;
    fullScr += QString("_SAVEAS 2018 \"%1\"\n(if (> (getvar \"DBMOD\") 0) (command \"_.QUIT\" \"_Y\") (command \"_.QUIT\"))\n").arg(outForAcad);

    QFile sf(scrPath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        return makeError("Failed to write temporary AutoCAD script file.");
    }
    sf.write(fullScr.toUtf8());
    sf.close();

    QStringList procArgs;
    if (!inputFile.isEmpty() && QFileInfo::exists(inputFile)) {
        procArgs << "/i" << QDir::toNativeSeparators(inputFile);
    }
    procArgs << "/s" << QDir::toNativeSeparators(scrPath) << "/l" << "ru-RU";

    QProcess proc;
    proc.start(exe, procArgs);
    const int timeoutMs = qBound(15, args.value("timeout_sec").toInt(120), 600) * 1000;
    AiStreamingProcessOptions sOpts;
    sOpts.timeoutMs = timeoutMs;
    sOpts.idlePromptTimeoutMs = qMin(20000, qMax(5000, timeoutMs / 2));
    sOpts.closeStdinImmediately = true;
    sOpts.autoDecodeConsoleText = true;
    sOpts.progressPrefix = QStringLiteral("AutoCAD Core Console (DWG)");
    const AiStreamingProcessResult sRes = AiToolCancellation::runStreamingProcess(proc, sOpts);
    const auto waitRes = sRes.waitResult;
    const QString stdOut = sRes.stdoutText.right(6000);
    const QString stdErr = sRes.stderrText.right(2000);
    if (waitRes != AiProcWaitResult::Finished) {
        QFile::remove(scrPath);
        if (!lspPath.isEmpty()) QFile::remove(lspPath);
        if (!downloadedTpl.isEmpty()) QFile::remove(downloadedTpl);
        if (waitRes == AiProcWaitResult::Cancelled) {
            return makeError("Создание DWG в AutoCAD Core Console остановлено пользователем.");
        }
        if (sRes.promptStalled) {
            return makeError(QStringLiteral("AutoCAD Core Console завис в ожидании ввода: «%1».").arg(sRes.lastPromptLine));
        }
        return makeError(QStringLiteral("AutoCAD Core Console timed out while creating DWG. Last output: %1").arg(sRes.lastMeaningfulLine));
    }

    QFile::remove(scrPath);
    if (!lspPath.isEmpty()) QFile::remove(lspPath);
    if (!downloadedTpl.isEmpty()) QFile::remove(downloadedTpl);

    QString commitErr;
    if (QFileInfo::exists(stagedDwg.path()) &&
        !AiFileBoundaryPolicy::atomicReplaceFile(stagedDwg.path(), outPath, true, &commitErr)) {
        return makeError(commitErr);
    }
    if (!commitErr.isEmpty() || QFileInfo::exists(stagedDwg.path()) || !QFileInfo::exists(outPath)) {
        return makeError(QString("DWG file was not created by AutoCAD.\nExit code: %1\nOutput:\n%2\n%3")
                             .arg(proc.exitCode())
                             .arg(stdOut, stdErr));
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"file_size", QFileInfo(outPath).size()},
        {"autocad_exit_code", proc.exitCode()},
        {"autocad_log_tail", stdOut.right(1500)}
    };

    const QJsonObject uploadInfo = uploadAndApplyMetadata(outPath, args);
    for (auto it = uploadInfo.constBegin(); it != uploadInfo.constEnd(); ++it) {
        res.insert(it.key(), it.value());
    }

    return makeOk(res);
}

QJsonObject AiCadOfficeEngine::extractDwgSpecData(const QJsonObject &args)
{
    const QString exe = findAcCoreConsole(args.value("accoreconsole_path").toString());
    if (exe.isEmpty()) {
        return makeError("AutoCAD Core Console (accoreconsole.exe) not found. "
                         "Install AutoCAD or set AUTOCAD_CORE_CONSOLE environment variable.");
    }

    struct TargetDwg {
        int plotId = 0;
        QString code;
        QString sheet;
        QString path;
        bool cleanupFile = false;
    };

    QList<TargetDwg> targets;
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    const QString localPath = args.value("dwg_path").toString().trimmed();
    const int plotId = args.value("plot_id").toInt(0);
    const int projectId = args.value("project_id").toInt(0);
    const QString section = args.value("section").toString().trimmed();
    const int maxDrawings = qBound(1, args.value("max_drawings").toInt(15), 40);

    const QJsonArray preparedTargets = args.value("_prepared_targets").toArray();
    if (!preparedTargets.isEmpty()) {
        for (const QJsonValue &tv : preparedTargets) {
            const QJsonObject to = tv.toObject();
            const QString p = to.value("path").toString();
            if (!p.isEmpty() && QFileInfo::exists(p)) {
                targets.append({to.value("plot_id").toInt(0), to.value("code").toString(), to.value("sheet").toString(), p, false});
            }
        }
        if (targets.isEmpty()) {
            return makeError("No prepared DWG files found.");
        }
    } else if (!localPath.isEmpty()) {
        if (!QFileInfo::exists(localPath)) {
            return makeError(QString("DWG file not found: %1").arg(localPath));
        }
        targets.append({0, QFileInfo(localPath).baseName(), "", localPath, false});
    } else if (plotId > 0) {
        auto *host = AiHostRegistry::host();
        AiHostDocumentInfo docInfo;
        if (!host->getDocumentInfo(plotId, docInfo)) return makeError(QString("Plot %1 not found.").arg(plotId));
        const QString dlPath = tempDir + QString("spec_%1_%2.dwg").arg(uid).arg(plotId);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, dlPath, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QString("Failed to download DWG for plot %1.").arg(plotId) : dlErr);
        }
        targets.append({plotId, docInfo.code, docInfo.sheet, dlPath, true});
    } else if (projectId > 0) {
        auto *host = AiHostRegistry::host();
        const QList<AiHostDocumentInfo> docs = host->listProjectDrawings(projectId, section, maxDrawings);
        for (const AiHostDocumentInfo &docInfo : docs) {
            const QString dlPath = tempDir + QString("spec_%1_%2.dwg").arg(uid).arg(docInfo.id);
            if (host->downloadDocumentFile(docInfo.id, dlPath)) {
                targets.append({docInfo.id, docInfo.code, docInfo.sheet, dlPath, true});
            }
        }
        if (targets.isEmpty()) {
            return makeError("No downloadable DWG drawings found in the specified project/section.");
        }
    } else {
        return makeError("Provide dwg_path, plot_id, or project_id.");
    }

    // Write reusable AutoLISP extractor once
    const QString lspPath = tempDir + QString("vp_extract_%1.lsp").arg(uid);
    {
        QFile lf(lspPath);
        if (!lf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            return makeError("Failed to write AutoLISP extractor.");
        }
        lf.write(kSpecExtractorLisp);
        lf.close();
    }
    QString lspForAcad = lspPath;
    lspForAcad.replace('\\', '/');

    QJsonArray drawingsJson;
    QMap<QString, int> globalBlockCounts;
    QMap<QString, QString> globalBlockSampleAttrs;

    for (const auto &t : targets) {
        if (AiToolCancellation::isCancelled()) {
            QFile::remove(lspPath);
            for (const auto &rem : targets) {
                if (rem.cleanupFile) QFile::remove(rem.path);
            }
            return makeError("Извлечение данных из DWG остановлено пользователем.");
        }
        const QString dumpPath = tempDir + QString("dump_%1_%2.tsv").arg(uid).arg(t.plotId);
        const QString scrPath = tempDir + QString("run_%1_%2.scr").arg(uid).arg(t.plotId);
        QString dumpForAcad = dumpPath;
        dumpForAcad.replace('\\', '/');

        {
            QFile sf(scrPath);
            if (sf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                sf.write(QString("FILEDIA 0\nCMDDIA 0\nEXPERT 5\nSECURELOAD 0\n(load \"%1\")\n(vp_extract_spec \"%2\")\n(if (> (getvar \"DBMOD\") 0) (command \"_.QUIT\" \"_Y\") (command \"_.QUIT\"))\n")
                             .arg(lspForAcad, dumpForAcad)
                             .toUtf8());
                sf.close();
            }
        }

        QProcess proc;
        proc.start(exe, QStringList{"/i", QDir::toNativeSeparators(t.path), "/s", QDir::toNativeSeparators(scrPath), "/l", "ru-RU"});
        AiStreamingProcessOptions extOpts;
        extOpts.timeoutMs = 90000;
        extOpts.idlePromptTimeoutMs = 20000;
        extOpts.closeStdinImmediately = true;
        extOpts.autoDecodeConsoleText = true;
        extOpts.progressPrefix = QStringLiteral("AutoCAD Core Console (извлечение спецификации)");
        const auto waitRes = AiToolCancellation::runStreamingProcess(proc, extOpts).waitResult;
        if (waitRes == AiProcWaitResult::Cancelled) {
            QFile::remove(scrPath);
            QFile::remove(dumpPath);
            QFile::remove(lspPath);
            for (const auto &rem : targets) {
                if (rem.cleanupFile) QFile::remove(rem.path);
            }
            return makeError("Извлечение данных из DWG остановлено пользователем.");
        }

        QJsonArray layersArr;
        QJsonArray textsArr;
        QMap<QString, int> blockCounts;
        QMap<QString, QString> blockAttrs;

        QFile df(dumpPath);
        if (df.open(QIODevice::ReadOnly | QIODevice::Text)) {
            while (!df.atEnd()) {
                const QString line = QString::fromUtf8(df.readLine()).trimmed();
                const QStringList parts = line.split('\t');
                if (parts.isEmpty()) continue;
                if (parts[0] == "LAYER" && parts.size() >= 2) {
                    layersArr.append(parts[1]);
                } else if (parts[0] == "BLOCK" && parts.size() >= 3) {
                    const QString bname = parts[1];
                    const QString blayer = parts[2];
                    const QString attrs = parts.size() >= 4 ? parts[3] : QString();
                    const QString key = bname + " | " + blayer;
                    blockCounts[key] += 1;
                    globalBlockCounts[key] += 1;
                    if (!attrs.isEmpty()) {
                        blockAttrs[key] = attrs;
                        if (!globalBlockSampleAttrs.contains(key)) {
                            globalBlockSampleAttrs[key] = attrs;
                        }
                    }
                } else if (parts[0] == "TEXT" && parts.size() >= 3 && textsArr.size() < 200) {
                    textsArr.append(QJsonObject{{"layer", parts[1]}, {"text", parts[2]}});
                }
            }
            df.close();
        }

        QJsonArray blocksSummary;
        for (auto it = blockCounts.cbegin(); it != blockCounts.cend(); ++it) {
            blocksSummary.append(QJsonObject{
                {"block_and_layer", it.key()},
                {"count", it.value()},
                {"sample_attrs", blockAttrs.value(it.key())}
            });
        }

        drawingsJson.append(QJsonObject{
            {"plot_id", t.plotId},
            {"code", t.code},
            {"sheet", t.sheet},
            {"layers_count", layersArr.size()},
            {"blocks", blocksSummary},
            {"texts_sample", textsArr}
        });

        QFile::remove(dumpPath);
        QFile::remove(scrPath);
        if (t.cleanupFile) QFile::remove(t.path);
    }

    QFile::remove(lspPath);

    QJsonArray aggBlocks;
    for (auto it = globalBlockCounts.cbegin(); it != globalBlockCounts.cend(); ++it) {
        aggBlocks.append(QJsonObject{
            {"block_and_layer", it.key()},
            {"total_count", it.value()},
            {"sample_attrs", globalBlockSampleAttrs.value(it.key())}
        });
    }

    return makeOk(QJsonObject{
        {"drawings_processed", drawingsJson.size()},
        {"aggregated_blocks", aggBlocks},
        {"drawings", drawingsJson}
    });
}

QJsonValue sanitizeDocxDirtyJsonKeys(const QJsonValue &v)
{
    if (v.isArray()) {
        const QJsonArray arr = v.toArray();
        QJsonArray out;
        for (const QJsonValue &iv : arr) out.append(sanitizeDocxDirtyJsonKeys(iv));
        return out;
    }
    if (!v.isObject()) return v;
    const QJsonObject obj = v.toObject();
    QJsonObject out;
    auto cleanKey = [](const QString &k) {
        QString c = k.trimmed();
        while (c.endsWith(QLatin1Char(':'))) c.chop(1);
        return c.trimmed();
    };
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (it.key() == cleanKey(it.key())) out.insert(it.key(), sanitizeDocxDirtyJsonKeys(it.value()));
    }
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString ck = cleanKey(it.key());
        if (it.key() != ck && !ck.isEmpty() && !out.contains(ck)) out.insert(ck, sanitizeDocxDirtyJsonKeys(it.value()));
    }
    return out;
}

bool countNonEmptyWordBlocks(const QJsonArray &blocks, int &nonEmptyCount)
{
    for (const QJsonValue &bv : blocks) {
        if (!bv.isObject()) continue;
        const QJsonObject bo = bv.toObject();
        const QString type = bo.value(QStringLiteral("type")).toString().trimmed().toLower();
        if (type == QLatin1String("table")) {
            if (!bo.value(QStringLiteral("headers")).toArray().isEmpty() ||
                !bo.value(QStringLiteral("rows")).toArray().isEmpty()) {
                ++nonEmptyCount;
            }
        } else if (type == QLatin1String("list") || type == QLatin1String("bullet_list") || type == QLatin1String("numbered_list")) {
            const QJsonArray items = bo.value(QStringLiteral("items")).toArray();
            for (const QJsonValue &iv : items) {
                if (!iv.toString().trimmed().isEmpty()) {
                    ++nonEmptyCount;
                    break;
                }
            }
        } else if (type == QLatin1String("image")) {
            if (!bo.value(QStringLiteral("path")).toString().trimmed().isEmpty() ||
                !bo.value(QStringLiteral("file_path")).toString().trimmed().isEmpty() ||
                !bo.value(QStringLiteral("data_url")).toString().trimmed().isEmpty()) {
                ++nonEmptyCount;
            }
        } else if (type == QLatin1String("title_block") || type == QLatin1String("title")) {
            if (!bo.value(QStringLiteral("title")).toString().trimmed().isEmpty() ||
                !bo.value(QStringLiteral("text")).toString().trimmed().isEmpty()) {
                ++nonEmptyCount;
            }
        } else if (type == QLatin1String("toc") || type == QLatin1String("signature_block") || type == QLatin1String("formula") ||
                   type == QLatin1String("divider") || type == QLatin1String("hr") || type == QLatin1String("rule")) {
            ++nonEmptyCount;
        } else if (bo.value(QStringLiteral("runs")).isArray() && !bo.value(QStringLiteral("runs")).toArray().isEmpty()) {
            ++nonEmptyCount;
        } else {
            if (!bo.value(QStringLiteral("text")).toString().trimmed().isEmpty() ||
                !bo.value(QStringLiteral("content")).toString().trimmed().isEmpty() ||
                !bo.value(QStringLiteral("title")).toString().trimmed().isEmpty()) {
                ++nonEmptyCount;
            }
        }
    }
    return nonEmptyCount > 0;
}

QJsonObject AiCadOfficeEngine::buildGostDocx(const QJsonObject &rawArgsIn)
{
    const QJsonObject rawArgs = sanitizeDocxDirtyJsonKeys(rawArgsIn).toObject();
    AiDrawingStandardProfile activeProfile = AiDrawingStandardProfile::gostSpdsDefault();
    if (rawArgs.value("standard_profile").isObject()) {
        QString profErr;
        if (!AiDrawingStandardProfile::fromJson(rawArgs.value("standard_profile").toObject(), activeProfile, &profErr)) {
            return makeError(profErr);
        }
    }
    const QJsonObject args = activeProfile.applyToDocxBuildArgs(rawArgs);
    const QJsonObject canonicalStamp = activeProfile.resolveCanonicalStampFields(args);
    const QString docType = args.value("doc_type").toString(QStringLiteral("gost_text_doc")).trimmed().toLower();
    AiWordStampFields stampFields;
    QString stampErr;
    if (!AiWordStampFields::resolveFromArgs(args, stampFields, &stampErr)) {
        return makeError(stampErr);
    }
    const QString code = stampFields.code;
    const QString stage = args.value("stage").toString().trimmed();
    const QString section = args.value("section").toString().trimmed();
    const QString projectName = stampFields.projectName;
    const QString organization = args.value("organization").toString().trimmed();
    const QString developer = args.value("developer").toString().trimmed();
    const QString checker = args.value("checker").toString().trimmed();
    const QString gip = args.value("gip").toString().trimmed();
    const QString normControl = args.value("norm_control").toString().trimmed();
    const QString approver = args.value("approver").toString().trimmed();
    QString introText = args.value("intro_text").toString().trimmed();
    QJsonArray customHeaders = args.value("headers").toArray();
    QJsonArray rows = args.value("rows").toArray();
    QJsonArray pagesArr = args.value("pages").toArray();
    QJsonArray blocksArr = args.value("blocks").toArray();
    // Fallback for gateways/models that pass document body serialized inside `content_json`
    if (pagesArr.isEmpty() && blocksArr.isEmpty() && rows.isEmpty() && introText.isEmpty()) {
        const QString cj = args.value("content_json").toString().trimmed();
        if (!cj.isEmpty()) {
            QJsonParseError pe;
            const QJsonDocument doc = QJsonDocument::fromJson(cj.toUtf8(), &pe);
            if (pe.error == QJsonParseError::NoError) {
                if (doc.isObject()) {
                    const QJsonObject co = doc.object();
                    if (co.value("pages").isArray()) pagesArr = co.value("pages").toArray();
                    if (co.value("blocks").isArray()) blocksArr = co.value("blocks").toArray();
                    if (co.value("rows").isArray()) rows = co.value("rows").toArray();
                    if (co.value("headers").isArray() && customHeaders.isEmpty()) customHeaders = co.value("headers").toArray();
                    if (co.value("intro_text").isString()) introText = co.value("intro_text").toString().trimmed();
                } else if (doc.isArray()) {
                    blocksArr = doc.array();
                }
            }
        }
    }
    if (!rows.isEmpty() && !rows.at(0).isArray() && !rows.at(0).isObject()) {
        rows = QJsonArray{QJsonValue(rows)};
    }
    const bool hasStructuredBody = !pagesArr.isEmpty() || !blocksArr.isEmpty();
    if (!hasStructuredBody && introText.isEmpty() && rows.isEmpty()) {
        return makeError(QStringLiteral(
            "build_gost_docx вызван БЕЗ содержимого документа (пустые pages, blocks, rows и intro_text). "
            "Пустой .docx не создан — передайте непустой массив pages или blocks (или строку content_json с JSON-структурой документа)."));
    }
    {
        QJsonObject effectiveCheck;
        if (!blocksArr.isEmpty()) effectiveCheck.insert(QStringLiteral("blocks"), blocksArr);
        if (!pagesArr.isEmpty()) effectiveCheck.insert(QStringLiteral("pages"), pagesArr);
        QString schemaErr;
        if (!AiWordBlockSchemaValidator::validatePagesOrBlocks(effectiveCheck, &schemaErr)) {
            return makeError(schemaErr);
        }
    }
    if (hasStructuredBody && introText.isEmpty() && rows.isEmpty()) {
        int nonEmptyBlocks = 0;
        if (!blocksArr.isEmpty()) {
            countNonEmptyWordBlocks(blocksArr, nonEmptyBlocks);
        }
        for (const QJsonValue &pv : pagesArr) {
            if (!pv.isObject()) continue;
            const QJsonObject po = pv.toObject();
            if (!po.value(QStringLiteral("blocks")).toArray().isEmpty()) {
                countNonEmptyWordBlocks(po.value(QStringLiteral("blocks")).toArray(), nonEmptyBlocks);
            } else if (!po.value(QStringLiteral("text")).toString().trimmed().isEmpty() ||
                       !po.value(QStringLiteral("title")).toString().trimmed().isEmpty()) {
                ++nonEmptyBlocks;
            }
        }
        if (nonEmptyBlocks == 0) {
            return makeError(QStringLiteral(
                "build_gost_docx вызван с пустыми блоками (0 непустых абзацев, заголовков или таблиц). "
                "Пустой .docx не создан — проверьте ключи блоков (type, text, level, headers, rows)."));
        }
    }
    const bool includeGostFrame = stampFields.includeGostFrame;
    const QString templatePathRaw = args.value("template_path").toString().trimmed();

    QString title = args.value("title").toString().trimmed();
    if (title.isEmpty()) {
        if (!args.value("name").toString().trimmed().isEmpty()) {
            title = args.value("name").toString().trimmed();
        } else if (docType == QStringLiteral("gost_drawing_list")) {
            title = QStringLiteral("Ведомость рабочих чертежей основного комплекта");
        } else if (!hasStructuredBody) {
            title = QStringLiteral("Спецификация оборудования, изделий и материалов");
        } else {
            title = QStringLiteral("Текстовый документ");
        }
    }

    QStringList legacyHeaders;
    if (!hasStructuredBody) {
        if (!customHeaders.isEmpty()) {
            for (const QJsonValue &v : customHeaders) legacyHeaders.append(v.toVariant().toString());
        } else if (docType == QStringLiteral("gost_drawing_list")) {
            legacyHeaders = {QStringLiteral("Лист"), QStringLiteral("Наименование"), QStringLiteral("Примечание")};
        } else {
            // Standard GOST 21.110-2013 Specification columns
            legacyHeaders = {
                QStringLiteral("Поз."),
                QStringLiteral("Наименование и техническая характеристика"),
                QStringLiteral("Тип, марка, обозначение документа"),
                QStringLiteral("Код продукции"),
                QStringLiteral("Поставщик"),
                QStringLiteral("Ед. изм."),
                QStringLiteral("Кол."),
                QStringLiteral("Масса 1 ед., кг"),
                QStringLiteral("Примечание")
            };
        }
    }

    const QString orientArg = args.value("orientation").toString(QStringLiteral("auto")).trimmed().toLower();
    bool landscape = false;
    if (orientArg == QStringLiteral("landscape") || orientArg == QStringLiteral("album")) {
        landscape = true;
    } else if (orientArg == QStringLiteral("portrait") || orientArg == QStringLiteral("book")) {
        landscape = false;
    } else {
        // Auto: structured multi-page GOST docs default to portrait (Form 5/6 text doc),
        // wide >=5-column specs default to landscape.
        landscape = !hasStructuredBody && (legacyHeaders.size() >= 5);
    }

    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    QString outPath = args.value("output_path").toString().trimmed();
    if (outPath.isEmpty()) {
        QString slug = code.isEmpty() ? QStringLiteral("gost_doc") : code;
        slug.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
        while (slug.contains(QStringLiteral("__"))) slug.replace(QStringLiteral("__"), QStringLiteral("_"));
        slug = slug.trimmed();
        if (slug.isEmpty() || slug == QStringLiteral("_")) slug = QStringLiteral("gost_doc");
        outPath = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, defaultTempDir())
                + QStringLiteral("%1_%2.docx").arg(slug, uid);
    }
    QDir().mkpath(QFileInfo(outPath).absolutePath());

    // Helper to render either structured pages/blocks OR legacy spec/table body
    auto renderBodyFragment = [&](WordOoxml::RenderContext &ctx) -> QString {
        if (hasStructuredBody) {
            return WordOoxml::renderPagesOrBlocksXml(pagesArr, blocksArr, ctx);
        }
        QString xml;
        xml += WordOoxml::renderSingleParagraphXml(title, true, false, 28, QStringLiteral("center"), 0, 120, 0, 0, 0, true);
        if (!projectName.isEmpty() || !code.isEmpty()) {
            QStringList metaParts;
            if (!projectName.isEmpty()) metaParts << (QStringLiteral("Объект: ") + projectName);
            if (!code.isEmpty()) metaParts << (QStringLiteral("Шифр: ") + code);
            if (!stage.isEmpty()) metaParts << (QStringLiteral("Стадия: ") + stage);
            if (!section.isEmpty()) metaParts << (QStringLiteral("Раздел: ") + section);
            if (!gip.isEmpty()) metaParts << (QStringLiteral("ГИП: ") + gip);
            xml += WordOoxml::renderSingleParagraphXml(metaParts.join(QStringLiteral("  |  ")),
                                                       false, false, 20, QStringLiteral("center"), 0, 120);
        }
        if (!introText.isEmpty()) {
            xml += WordOoxml::renderMultiLineParagraphXml(introText, false, false, 24, QStringLiteral("both"), 0, 120, true);
        }
        if (!legacyHeaders.isEmpty() || !rows.isEmpty()) {
            xml += WordOoxml::renderTableXml(QString(), legacyHeaders, rows,
                                             args.value("col_widths_pct").toArray(), 18, ctx,
                                             QJsonArray(), ctx.defaultHeaderFill);
        }
        return xml;
    };

    // Path B: Reuse a corporate .docx/.doc template (preserves its GOST frame, headers, footers, styles!)
    if (!templatePathRaw.isEmpty()) {
        if (!QFileInfo::exists(templatePathRaw)) {
            return makeError(QStringLiteral("Файл шаблона Word не найден: %1").arg(templatePathRaw));
        }
        QString editableTpl = templatePathRaw;
        QString convTpl;
        {
            QFile mf(templatePathRaw);
            QByteArray magic;
            if (mf.open(QIODevice::ReadOnly)) {
                magic = mf.read(16);
                mf.close();
            }
            if (!magic.startsWith("PK\x03\x04")) {
                QString comErr;
#ifdef Q_OS_WIN
                convTpl = defaultTempDir() + QStringLiteral("gost_tpl_conv_%1.docx").arg(uid);
                if (convertLegacyOfficeViaCom(templatePathRaw, convTpl, false, &comErr, 16)) {
                    editableTpl = convTpl;
                } else
#endif
                {
                    return makeError(QStringLiteral("Шаблон Word должен быть в формате .docx (конвертация старого формата не удалась: %1).")
                                         .arg(comErr.isEmpty() ? QStringLiteral("Word COM недоступен") : comErr));
                }
            }
        }

        AiOoxmlWorkDir workTempDir(QStringLiteral("gost_tpl_work"));
        if (!workTempDir.isValid()) {
            if (!convTpl.isEmpty()) QFile::remove(convTpl);
            return makeError(QStringLiteral("Не удалось создать временный каталог для шаблона Word."));
        }
        const QString workDir = workTempDir.path();
        QString err;
        if (!extractZipToDir(editableTpl, workDir, &err)) {
            if (!convTpl.isEmpty()) QFile::remove(convTpl);
            return makeError(QStringLiteral("Не удалось распаковать шаблон Word: %1").arg(err));
        }
        if (!convTpl.isEmpty()) QFile::remove(convTpl);

        WordOoxml::RenderContext ctx;
        ctx.defaultHeaderFill = WordOoxml::normalizeHexColor(args.value("header_fill").toString(), true);
        WordOoxml::detectDefaultFontFromWorkDir(workDir, ctx.defaultFont, ctx.defaultHalfPt);
        if (!args.value(QStringLiteral("default_font")).toString().trimmed().isEmpty()) {
            ctx.defaultFont = args.value(QStringLiteral("default_font")).toString().trimmed();
        }
        if (args.contains(QStringLiteral("default_font_size_pt")) && args.value(QStringLiteral("default_font_size_pt")).isDouble()) {
            ctx.defaultHalfPt = qBound(10, qRound(args.value(QStringLiteral("default_font_size_pt")).toDouble(12.0) * 2.0), 144);
        }
        ctx.defaultColor = WordOoxml::normalizeHexColor(args.value(QStringLiteral("default_color")).toString(), false);
        ctx.headingColor = WordOoxml::normalizeHexColor(args.value(QStringLiteral("heading_color")).toString(), false);
        ctx.nextRelIdNum = WordOoxml::scanNextRelIdNum(workDir);
        ctx.nextImgIndex = WordOoxml::scanNextMediaIndex(workDir);
        {
            AiOoxmlIdAllocator idAlloc;
            idAlloc.scanWorkDir(workDir);
            ctx.nextDocPrId = static_cast<int>(idAlloc.nextDrawingId());
        }

        // Read word/document.xml, replace body preserving <w:sectPr>
        const QString docXmlPath = workDir + QStringLiteral("/word/document.xml");
        QDomDocument dom;
        {
            QFile df(docXmlPath);
            if (!df.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContentPreserveSpaces(dom, &df)) {
                return makeError(QStringLiteral("Повреждённый шаблон Word: отсутствует или некорректен word/document.xml."));
            }
        }
        ctx.landscape = (orientArg == QStringLiteral("auto"))
            ? WordOoxml::detectLandscapeFromDom(dom)
            : landscape;
        ctx.currentGeom.landscape = ctx.landscape;
        QDomElement body = dom.documentElement().firstChildElement(QStringLiteral("w:body"));
        const QString bodyFrag = renderBodyFragment(ctx);
        if (!WordOoxml::insertFragmentIntoBody(dom, body, bodyFrag, true)) {
            return makeError(QStringLiteral("Не удалось вставить содержимое в тело шаблона Word."));
        }
        {
            QFile df(docXmlPath);
            if (df.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                df.write(dom.toByteArray(-1));
                df.close();
            }
        }

        // Optional text replacements in headers/footers (e.g. placeholders in template stamp)
        const QJsonObject tplReplacements = args.value("replacements").toObject();
        if (!tplReplacements.isEmpty()) {
            QDir wordDir(workDir + QStringLiteral("/word"));
            for (const QString &hf : wordDir.entryList(QStringList{QStringLiteral("header*.xml"), QStringLiteral("footer*.xml")}, QDir::Files)) {
                const QString fullHf = wordDir.filePath(hf);
                QDomDocument hdom;
                QFile f(fullHf);
                if (!f.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContentPreserveSpaces(hdom, &f)) continue;
                f.close();
                const QDomNodeList pList = hdom.elementsByTagName(QStringLiteral("w:p"));
                for (int i = 0; i < pList.count(); ++i) {
                    const QDomNodeList tNodes = pList.at(i).toElement().elementsByTagName(QStringLiteral("w:t"));
                    if (tNodes.isEmpty()) continue;
                    QString combined;
                    for (int k = 0; k < tNodes.count(); ++k) combined += tNodes.at(k).toElement().text();
                    QString updated = combined;
                    for (auto it = tplReplacements.constBegin(); it != tplReplacements.constEnd(); ++it) {
                        if (!it.key().isEmpty()) updated.replace(it.key(), it.value().toVariant().toString());
                    }
                    if (updated != combined) {
                        QDomElement firstT = tNodes.at(0).toElement();
                        firstT.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                        while (firstT.hasChildNodes()) firstT.removeChild(firstT.firstChild());
                        firstT.appendChild(hdom.createTextNode(updated));
                        for (int k = 1; k < tNodes.count(); ++k) {
                            QDomElement extra = tNodes.at(k).toElement();
                            while (extra.hasChildNodes()) extra.removeChild(extra.firstChild());
                        }
                    }
                }
                if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    f.write(hdom.toByteArray(-1));
                    f.close();
                }
            }
        }

        if (!ctx.images.isEmpty()) {
            WordOoxml::injectMediaAndRelsIntoWorkDir(workDir, ctx.images);
        }
        if (!ctx.hyperlinks.isEmpty()) {
            WordOoxml::injectHyperlinksIntoWorkDir(workDir, ctx.hyperlinks);
        }

        if (AiToolCancellation::isCancelled()) {
            return makeError(QStringLiteral("Сборка документа Word остановлена пользователем."));
        }

        const bool packed = packDirToStoreZip(workDir, outPath);
        if (!packed) {
            return makeError(QStringLiteral("Не удалось сохранить .docx на основе шаблона: %1").arg(outPath));
        }

        QJsonObject res{
            {"output_path", QDir::toNativeSeparators(outPath)},
            {"used_template", true},
            {"gost_frame", true},
            {"profile_id", activeProfile.profileId},
            {"canonical_stamp_fields", canonicalStamp},
            {"orientation", ctx.landscape ? QStringLiteral("landscape") : QStringLiteral("portrait")},
            {"pages_rendered", ctx.pagesRendered},
            {"blocks_rendered", ctx.blocksRendered},
            {"tables_rendered", ctx.tablesRendered},
            {"rows_written", ctx.rowsWritten},
            {"images_embedded", ctx.imagesEmbedded},
            {"generated", true}
        };
        if (!ctx.warnings.isEmpty()) res.insert("warnings", QJsonArray::fromStringList(ctx.warnings));
        if (args.value("also_export_pdf").toBool(false)) {
            const QJsonObject pdfRes = convertToPdf(QJsonObject{
                {"file_path", outPath},
                {"preview_pages", args.value("preview_pages").toInt(0)}
            });
            if (pdfRes.value("ok").toBool()) {
                const QJsonObject pr = pdfRes.value("result").toObject();
                res.insert("pdf_output_path", pr.value("output_path"));
                res.insert("pdf_page_count", pr.value("page_count"));
                if (pr.contains("_vision_images")) res.insert("_vision_images", pr.value("_vision_images"));
            } else {
                res.insert("pdf_export_warning", pdfRes.value("error").toString());
            }
        }
        const QJsonObject uploadInfo = uploadAndApplyMetadata(outPath, args);
        for (auto it = uploadInfo.constBegin(); it != uploadInfo.constEnd(); ++it) {
            res.insert(it.key(), it.value());
        }
        return makeOk(res);
    }

    // Path A: Build complete .docx from scratch — universal (non-GOST) OR GOST R 21.101-2020 with
    // real frame + Form 5 & Form 6 footers, styles.xml for Heading1..6/Quote/TOC, custom fonts/colors,
    // custom headers/footers & page numbers, hyperlinks, and mixed A4/A3/A5/Letter/Legal sections!
    WordOoxml::RenderContext ctx;
    ctx.landscape = landscape;
    ctx.includeGostFrame = includeGostFrame;
    ctx.defaultHeaderFill = WordOoxml::normalizeHexColor(args.value("header_fill").toString(), true);
    if (!args.value(QStringLiteral("default_font")).toString().trimmed().isEmpty()) {
        ctx.defaultFont = args.value(QStringLiteral("default_font")).toString().trimmed();
    }
    if (args.contains(QStringLiteral("default_font_size_pt")) && args.value(QStringLiteral("default_font_size_pt")).isDouble()) {
        ctx.defaultHalfPt = qBound(10, qRound(args.value(QStringLiteral("default_font_size_pt")).toDouble(12.0) * 2.0), 144);
    }
    ctx.defaultColor = WordOoxml::normalizeHexColor(args.value(QStringLiteral("default_color")).toString(), false);
    ctx.headingColor = WordOoxml::normalizeHexColor(args.value(QStringLiteral("heading_color")).toString(), false);
    ctx.currentGeom.landscape = landscape;
    const QString paperSizeArg = args.value("paper_size").toString(QStringLiteral("A4")).trimmed().toUpper();
    if (paperSizeArg == QStringLiteral("A3") || paperSizeArg == QStringLiteral("A4") || paperSizeArg == QStringLiteral("A5")) {
        ctx.currentGeom.paperSize = paperSizeArg;
    } else if (paperSizeArg == QStringLiteral("LETTER")) {
        ctx.currentGeom.paperSize = QStringLiteral("Letter");
    } else if (paperSizeArg == QStringLiteral("LEGAL")) {
        ctx.currentGeom.paperSize = QStringLiteral("Legal");
    }
    WordOoxml::applyCustomMarginsAndCols(args, ctx.currentGeom);

    const QString customHeaderText = args.value(QStringLiteral("header_text")).toString().trimmed();
    const QString customFooterText = args.value(QStringLiteral("footer_text")).toString().trimmed();
    const bool customPageNumbers = args.value(QStringLiteral("page_numbers")).toBool(false);
    const QString customHeaderAlign = args.value(QStringLiteral("header_align")).toString(QStringLiteral("right")).trimmed();
    const QString customFooterAlign = args.value(QStringLiteral("footer_align")).toString(QStringLiteral("center")).trimmed();
    const bool hasCustomHeader = !includeGostFrame && !customHeaderText.isEmpty();
    const bool hasCustomFooter = !includeGostFrame && (!customFooterText.isEmpty() || customPageNumbers);

    // Determine Section 1's page geometry (first page may override default orientation/paper_size/margins/columns)
    WordOoxml::PageGeom firstSecGeom = ctx.currentGeom;
    if (!pagesArr.isEmpty() && pagesArr.at(0).isObject()) {
        firstSecGeom = WordOoxml::resolvePageGeom(pagesArr.at(0).toObject(), ctx.currentGeom);
        ctx.currentGeom = firstSecGeom;
        ctx.landscape = firstSecGeom.landscape;
    }

    const QString rIdHdr1 = hasCustomHeader ? QStringLiteral("rIdHdr1") : QString();
    const QString rIdFtr1 = includeGostFrame ? QStringLiteral("rIdFtr1") : QString();
    const QString rIdFtr2 = (includeGostFrame || hasCustomFooter) ? QStringLiteral("rIdFtr2") : QString();

    QString bodyXml;
    if (hasStructuredBody) {
        bodyXml = WordOoxml::renderPagesOrBlocksXml(pagesArr, blocksArr, ctx, true, rIdFtr1, rIdFtr2, rIdHdr1);
    } else {
        bodyXml = renderBodyFragment(ctx);
    }

    // Optional organization emblem / logo inside Form 5 bottom-right cell
    WordOoxml::EmbeddedImage orgLogo;
    bool hasOrgLogo = false;
    const QString orgLogoPath = args.value("organization_logo_path").toString().trimmed();
    if (includeGostFrame && !orgLogoPath.isEmpty()) {
        const double maxLogoH = organization.isEmpty() ? 13.0 : 8.8;
        hasOrgLogo = WordOoxml::loadLogoForStamp(orgLogoPath, 44.0, maxLogoH, orgLogo, ctx.warnings);
    }

    const bool hasExtraSections = !ctx.extraFooters.isEmpty();
    const QString finalFtrFirst = hasExtraSections ? QString() : rIdFtr1;
    const QString finalFtrDefault = hasExtraSections ? ctx.extraFooters.last().rId : rIdFtr2;

    QString docXml;
    docXml += QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">\n"
        "<w:body>\n");
    docXml += bodyXml;
    docXml += WordOoxml::buildSectPrForGeom(ctx.currentGeom, includeGostFrame, finalFtrFirst, finalFtrDefault,
                                            hasExtraSections || ctx.sectionsRendered > 1, rIdHdr1);
    docXml += QStringLiteral("</w:body></w:document>\n");

    // [Content_Types].xml
    QString ctXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
    bool hasPng = false, hasJpg = false;
    for (const auto &im : ctx.images) {
        if (im.ext == QStringLiteral("png")) hasPng = true;
        if (im.ext == QStringLiteral("jpg") || im.ext == QStringLiteral("jpeg")) hasJpg = true;
    }
    if (hasOrgLogo) {
        if (orgLogo.ext == QStringLiteral("png")) hasPng = true;
        if (orgLogo.ext == QStringLiteral("jpg") || orgLogo.ext == QStringLiteral("jpeg")) hasJpg = true;
    }
    if (hasPng) ctXml += QStringLiteral("<Default Extension=\"png\" ContentType=\"image/png\"/>");
    if (hasJpg) ctXml += QStringLiteral("<Default Extension=\"jpg\" ContentType=\"image/jpeg\"/>");
    ctXml += QStringLiteral(
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "<Override PartName=\"/word/settings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml\"/>");
    if (hasCustomHeader) {
        ctXml += QStringLiteral("<Override PartName=\"/word/header1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml\"/>");
    }
    if (includeGostFrame) {
        ctXml += QStringLiteral(
            "<Override PartName=\"/word/footer1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml\"/>"
            "<Override PartName=\"/word/footer2.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml\"/>");
        for (const auto &ef : ctx.extraFooters) {
            ctXml += QStringLiteral("<Override PartName=\"/word/%1\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml\"/>")
                         .arg(ef.fileName);
        }
    } else if (hasCustomFooter) {
        ctXml += QStringLiteral("<Override PartName=\"/word/footer2.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml\"/>");
    }
    QJsonObject customDocProps = args.value("doc_properties").toObject();
    auto putPropIfMissing = [&](const QString &propName, const QString &val) {
        if (!val.isEmpty() && !customDocProps.contains(propName)) {
            customDocProps.insert(propName, val);
        }
    };
    putPropIfMissing(QStringLiteral("AiProfileId"), activeProfile.profileId);
    putPropIfMissing(QStringLiteral("DocumentCode"), canonicalStamp.value(QStringLiteral("document_code")).toString());
    putPropIfMissing(QStringLiteral("ProjectName"), canonicalStamp.value(QStringLiteral("project_name")).toString());
    putPropIfMissing(QStringLiteral("Organization"), canonicalStamp.value(QStringLiteral("organization")).toString());
    putPropIfMissing(QStringLiteral("Stage"), canonicalStamp.value(QStringLiteral("stage")).toString());
    putPropIfMissing(QStringLiteral("Section"), canonicalStamp.value(QStringLiteral("section")).toString());
    putPropIfMissing(QStringLiteral("Developer"), canonicalStamp.value(QStringLiteral("developer")).toString());
    putPropIfMissing(QStringLiteral("Checker"), canonicalStamp.value(QStringLiteral("checker")).toString());
    putPropIfMissing(QStringLiteral("ChiefEngineer"), canonicalStamp.value(QStringLiteral("chief_engineer")).toString());
    putPropIfMissing(QStringLiteral("NormControl"), canonicalStamp.value(QStringLiteral("norm_control")).toString());
    putPropIfMissing(QStringLiteral("Approver"), canonicalStamp.value(QStringLiteral("approver")).toString());
    putPropIfMissing(QStringLiteral("DrawingTitle"), title);
    if (!customDocProps.isEmpty()) {
        ctXml += QStringLiteral("<Override PartName=\"/docProps/custom.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.custom-properties+xml\"/>");
    }
    ctXml += QStringLiteral("</Types>");

    QString rootRelsStr = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>");
    if (!customDocProps.isEmpty()) {
        rootRelsStr += QStringLiteral(
            "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/custom-properties\" Target=\"docProps/custom.xml\"/>");
    }
    rootRelsStr += QStringLiteral("</Relationships>");

    // word/_rels/document.xml.rels
    QString docRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rIdSet1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings\" Target=\"settings.xml\"/>"
        "<Relationship Id=\"rIdSty1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>");
    if (hasCustomHeader) {
        docRelsXml += QStringLiteral(
            "<Relationship Id=\"rIdHdr1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" Target=\"header1.xml\"/>");
    }
    if (includeGostFrame) {
        docRelsXml += QStringLiteral(
            "<Relationship Id=\"rIdFtr1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer\" Target=\"footer1.xml\"/>"
            "<Relationship Id=\"rIdFtr2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer\" Target=\"footer2.xml\"/>");
        for (const auto &ef : ctx.extraFooters) {
            docRelsXml += QStringLiteral(
                "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer\" Target=\"%2\"/>")
                .arg(ef.rId, ef.fileName);
        }
    } else if (hasCustomFooter) {
        docRelsXml += QStringLiteral(
            "<Relationship Id=\"rIdFtr2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer\" Target=\"footer2.xml\"/>");
    }
    for (const auto &im : ctx.images) {
        docRelsXml += QStringLiteral(
            "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"media/%2\"/>")
            .arg(im.rId, WordOoxml::xmlEsc(im.fileName));
    }
    for (const auto &hl : ctx.hyperlinks) {
        docRelsXml += QStringLiteral(
            "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" Target=\"%2\" TargetMode=\"External\"/>")
            .arg(WordOoxml::xmlEsc(hl.rId), WordOoxml::xmlEsc(hl.url));
    }
    docRelsXml += QStringLiteral("</Relationships>");

    QList<QPair<QString, QByteArray>> entries = {
        {QStringLiteral("[Content_Types].xml"), ctXml.toUtf8()},
        {QStringLiteral("_rels/.rels"), rootRelsStr.toUtf8()},
        {QStringLiteral("word/_rels/document.xml.rels"), docRelsXml.toUtf8()},
        {QStringLiteral("word/styles.xml"), WordOoxml::buildStylesXml(ctx.defaultFont, ctx.defaultHalfPt, ctx.defaultColor, ctx.headingColor)},
        {QStringLiteral("word/settings.xml"), WordOoxml::buildSettingsXml(includeGostFrame)},
        {QStringLiteral("word/document.xml"), docXml.toUtf8()}
    };
    if (hasCustomHeader) {
        entries.append({QStringLiteral("word/header1.xml"),
                        WordOoxml::buildSimpleHeaderOrFooterXml(true, customHeaderText, false, customHeaderAlign,
                                                                ctx.defaultFont, qMax(16, ctx.defaultHalfPt - 4),
                                                                QStringLiteral("595959"))});
    }
    if (!includeGostFrame && hasCustomFooter) {
        entries.append({QStringLiteral("word/footer2.xml"),
                        WordOoxml::buildSimpleHeaderOrFooterXml(false, customFooterText, customPageNumbers, customFooterAlign,
                                                                ctx.defaultFont, qMax(16, ctx.defaultHalfPt - 4),
                                                                QStringLiteral("595959"))});
    }
    if (!customDocProps.isEmpty()) {
        QString cpXml = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/custom-properties\" "
            "xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\">");
        int pid = 2;
        for (auto it = customDocProps.constBegin(); it != customDocProps.constEnd(); ++it) {
            cpXml += QStringLiteral("<property fmtid=\"{D5CDD505-2E9C-101B-9397-08002B2CF9AE}\" pid=\"%1\" name=\"%2\"><vt:lpwstr>%3</vt:lpwstr></property>")
                         .arg(pid++).arg(WordOoxml::xmlEsc(it.key()), WordOoxml::xmlEsc(it.value().toVariant().toString()));
        }
        cpXml += QStringLiteral("</Properties>");
        entries.append({QStringLiteral("docProps/custom.xml"), cpXml.toUtf8()});
    }
    if (includeGostFrame) {
        entries.append({QStringLiteral("word/footer1.xml"),
                        WordOoxml::buildGostForm5FooterXml(code, projectName, title, stage, organization,
                                                           developer, checker, gip, normControl, approver,
                                                           firstSecGeom, qMax(1, ctx.pagesRendered),
                                                           hasOrgLogo ? &orgLogo : nullptr)});
        entries.append({QStringLiteral("word/footer2.xml"),
                        WordOoxml::buildGostForm6FooterXml(code, firstSecGeom)});
        for (const auto &ef : ctx.extraFooters) {
            entries.append({QStringLiteral("word/") + ef.fileName,
                            WordOoxml::buildGostForm6FooterXml(code, ef.geom)});
        }
        if (hasOrgLogo) {
            const QString ftrRelsXml = QStringLiteral(
                "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"media/%2\"/>"
                "</Relationships>")
                .arg(orgLogo.rId, WordOoxml::xmlEsc(orgLogo.fileName));
            entries.append({QStringLiteral("word/_rels/footer1.xml.rels"), ftrRelsXml.toUtf8()});
            entries.append({QStringLiteral("word/media/") + orgLogo.fileName, orgLogo.data});
        }
    }
    for (const auto &im : ctx.images) {
        entries.append({QStringLiteral("word/media/") + im.fileName, im.data});
    }

    if (!writeStoreZip(outPath, entries)) {
        return makeError(QString("Failed to write GOST .docx file: %1").arg(outPath));
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"gost_frame", includeGostFrame},
        {"profile_id", activeProfile.profileId},
        {"canonical_stamp_fields", canonicalStamp},
        {"gost_stamps", includeGostFrame ? QStringLiteral("GOST R 21.101-2020 Form 5 (page 1) + Form 6 (pages 2+)") : QStringLiteral("none")},
        {"orientation", firstSecGeom.landscape ? QStringLiteral("landscape") : QStringLiteral("portrait")},
        {"sections_rendered", ctx.sectionsRendered},
        {"pages_rendered", ctx.pagesRendered},
        {"blocks_rendered", ctx.blocksRendered},
        {"tables_rendered", ctx.tablesRendered},
        {"rows_written", ctx.rowsWritten},
        {"columns", legacyHeaders.size()},
        {"images_embedded", ctx.imagesEmbedded},
        {"generated", true}
    };
    if (!ctx.warnings.isEmpty()) {
        res.insert("warnings", QJsonArray::fromStringList(ctx.warnings));
    }

    if (args.value("also_export_pdf").toBool(false)) {
        const QJsonObject pdfRes = convertToPdf(QJsonObject{
            {"file_path", outPath},
            {"preview_pages", args.value("preview_pages").toInt(0)}
        });
        if (pdfRes.value("ok").toBool()) {
            const QJsonObject pr = pdfRes.value("result").toObject();
            res.insert("pdf_output_path", pr.value("output_path"));
            res.insert("pdf_page_count", pr.value("page_count"));
            if (pr.contains("_vision_images")) res.insert("_vision_images", pr.value("_vision_images"));
        } else {
            res.insert("pdf_export_warning", pdfRes.value("error").toString());
        }
    }

    const QJsonObject uploadInfo = uploadAndApplyMetadata(outPath, args);
    for (auto it = uploadInfo.constBegin(); it != uploadInfo.constEnd(); ++it) {
        res.insert(it.key(), it.value());
    }
    return makeOk(res);
}

QJsonObject AiCadOfficeEngine::buildGostXlsx(const QJsonObject &args)
{
    const QString sheetName = args.value("sheet_name").toString(QStringLiteral("Спецификация")).trimmed().left(31);
    const QString title = args.value("title").toString(QStringLiteral("Спецификация оборудования, изделий и материалов")).trimmed();
    const QString code = args.value("code").toString().trimmed();
    const QString projectName = args.value("project_name").toString().trimmed();
    const QJsonArray customHeaders = args.value("headers").toArray();
    QJsonArray rows = args.value("rows").toArray();
    if (!rows.isEmpty() && !rows.at(0).isArray() && !rows.at(0).isObject()) {
        rows = QJsonArray{QJsonValue(rows)};
    }

    QStringList headers;
    if (!customHeaders.isEmpty()) {
        for (const QJsonValue &v : customHeaders) headers.append(v.toString());
    } else {
        headers = {
            "Поз.",
            "Наименование и техническая характеристика",
            "Тип, марка, обозначение документа",
            "Код продукции",
            "Поставщик",
            "Ед. изм.",
            "Кол.",
            "Масса 1 ед., кг",
            "Примечание"
        };
    }

    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    QString outPath = args.value("output_path").toString().trimmed();
    if (outPath.isEmpty()) {
        outPath = defaultTempDir() + QString("gost_spec_%1.xlsx").arg(uid);
    }

    // Build SpreadsheetML sheet1.xml using inlineStr so no sharedStrings indexing bugs can happen
    QString sheetXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<sheetData>";

    int rowNum = 1;
    auto addExcelRow = [&](const QStringList &cells, int styleIdx) {
        sheetXml += QString("<row r=\"%1\">").arg(rowNum);
        for (int c = 0; c < cells.size(); ++c) {
            const QString ref = colIndexToLetters(c) + QString::number(rowNum);
            sheetXml += QString("<c r=\"%1\" t=\"inlineStr\" s=\"%2\"><is><t>%3</t></is></c>")
                            .arg(ref)
                            .arg(styleIdx)
                            .arg(xmlEscape(cells[c]));
        }
        sheetXml += "</row>";
        rowNum++;
    };

    addExcelRow({title}, 1);
    if (!projectName.isEmpty() || !code.isEmpty()) {
        addExcelRow({QString("Проект: %1  |  Шифр: %2").arg(projectName, code)}, 0);
    }
    rowNum++; // blank spacer row
    addExcelRow(headers, 2);

    for (const QJsonValue &rv : rows) {
        QStringList cellVals;
        if (rv.isArray()) {
            for (const QJsonValue &cv : rv.toArray()) cellVals.append(cv.toVariant().toString());
        } else if (rv.isObject()) {
            const QJsonObject ro = rv.toObject();
            for (const QString &h : headers) cellVals.append(ro.value(h).toVariant().toString());
        }
        addExcelRow(cellVals, 3);
    }

    sheetXml += "</sheetData></worksheet>";

    const QByteArray stylesXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<fonts count=\"2\">"
        "<font><sz val=\"10\"/><name val=\"Arial\"/></font>"
        "<font><b/><sz val=\"11\"/><name val=\"Arial\"/></font>"
        "</fonts>"
        "<fills count=\"3\">"
        "<fill><patternFill patternType=\"none\"/></fill>"
        "<fill><patternFill patternType=\"gray125\"/></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FFEAEAEA\"/></patternFill></fill>"
        "</fills>"
        "<borders count=\"2\">"
        "<border><left/><right/><top/><bottom/><diagonal/></border>"
        "<border><left style=\"thin\"/><right style=\"thin\"/><top style=\"thin\"/><bottom style=\"thin\"/></border>"
        "</borders>"
        "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
        "<cellXfs count=\"4\">"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
        "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
        "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"2\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\"/>"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyBorder=\"1\"/>"
        "</cellXfs>"
        "</styleSheet>";

    const QByteArray workbookXml = QString(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<sheets><sheet name=\"%1\" sheetId=\"1\" r:id=\"rId1\"/></sheets>"
        "</workbook>").arg(xmlEscape(sheetName)).toUtf8();

    const QByteArray wbRelsXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
        "</Relationships>";

    const QByteArray rootRelsXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
        "</Relationships>";

    const QByteArray contentTypesXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
        "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
        "</Types>";

    const QList<QPair<QString, QByteArray>> entries = {
        {"[Content_Types].xml", contentTypesXml},
        {"_rels/.rels", rootRelsXml},
        {"xl/workbook.xml", workbookXml},
        {"xl/_rels/workbook.xml.rels", wbRelsXml},
        {"xl/styles.xml", stylesXml},
        {"xl/worksheets/sheet1.xml", sheetXml.toUtf8()}
    };

    if (!writeStoreZip(outPath, entries)) {
        return makeError(QString("Failed to write GOST .xlsx file: %1").arg(outPath));
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"rows_written", rows.size()},
        {"columns", headers.size()},
        {"generated", true}
    };

    const QJsonObject uploadInfo = uploadAndApplyMetadata(outPath, args);
    for (auto it = uploadInfo.constBegin(); it != uploadInfo.constEnd(); ++it) {
        res.insert(it.key(), it.value());
    }
    return makeOk(res);
}

QJsonObject AiCadOfficeEngine::parseExpertiseRemarks(const QJsonObject &args)
{
    QJsonObject readArgs = args;
    // A remark past a reading limit would be lost silently, so the whole document is read.
    if (!readArgs.contains("max_chars")) readArgs.insert("full_read", true);
    if (!readArgs.contains("include_vision_for_scans")) readArgs.insert("include_vision_for_scans", false);

    const QJsonObject docRes = readDocumentContent(readArgs);
    if (!docRes.value("ok").toBool()) {
        return docRes;
    }

    const QJsonObject r = docRes.value("result").toObject();
    const int maxRemarks = qBound(1, args.value("max_remarks").toInt(150), 300);
    const int firstRemark = qMax(1, args.value("first_remark").toInt(1));
    QStringList warnings;

    static const QRegularExpression kNormRe(
        R"((?:СП|ГОСТ|СНиП|ПУЭ|ПП\s*РФ|ФЗ|СанПиН|НПБ|РД|ТСН)\s*(?:Р\s*)?\d[\d\.\-/:]*(?:\s*(?:п\.|пункт|разд\.|табл\.)\s*[\d\.]+)?)",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kSectionHintRe(
        R"((?:Том\s*\d[\d\.]*|Раздел\s*\d[\d\.]*|\b(?:ПЗ|ПЗУ|СПОЗУ|АР|КР|КЖ|КМ|КД|ИОС|ЭОМ|ЭО|ЭМ|ЭН|ЭС|ВК|НВК|ОВ|ОВиК|ТС|ГСВ|ГСН|СС|АК|АТХ|ТХ|ПОС|ПОД|ООС|ПБ|МЭЭ|ОДИ|СМ|СД|ИГДИ|ИГИ|ИЭИ)\b))");

    auto extractNorms = [&](const QString &txt) -> QString {
        QStringList found;
        auto it = kNormRe.globalMatch(txt);
        while (it.hasNext() && found.size() < 20) {
            const QString s = it.next().captured(0).simplified();
            if (!found.contains(s, Qt::CaseInsensitive)) found.append(s);
        }
        return found.join(QStringLiteral("; "));
    };

    auto extractSectionHint = [&](const QString &txt) -> QString {
        const auto m = kSectionHintRe.match(txt);
        return m.hasMatch() ? m.captured(0).simplified() : QString();
    };

    QJsonArray remarks;
    QString parseMode;

    // Strategy 1: Parse structured tables from Word (.docx), Excel (.xlsx) or PDF
    struct RemarkColumns { int num = -1, sec = -1, text = -1, norm = -1, resp = -1, width = 0; };
    RemarkColumns openTable;      // columns of the last table of remarks: a part on the next page has no header
    QString currentSection;
    QStringList rowsWithoutText;
    int withoutNumber = 0;
    static const QRegularExpression kHasDigit(QStringLiteral("\\d"));
    static const QRegularExpression kSheetPart(QStringLiteral("[,;]?\\s*(?:лист|л\\.).*$"), QRegularExpression::CaseInsensitiveOption);
    auto parseTableRows = [&](const QJsonArray &rowsArr, bool linesAreRows) {
        RemarkColumns cols;
        int firstRow = 0;
        for (int rIdx = 0; rIdx < qMin(5, int(rowsArr.size())) && cols.text < 0; ++rIdx) {
            const QJsonArray row = rowsArr[rIdx].toArray();
            RemarkColumns found;
            for (int c = 0; c < row.size(); ++c) {
                const QString h = row[c].toString().toLower().simplified();
                // "Замечание 19: ..." is a remark, not the heading of a column.
                if (h.isEmpty() || h.size() > 80 || h.contains(kHasDigit)) continue;
                const bool numberHeading = h == QLatin1String("№") || h.contains(QStringLiteral("п/п")) || h.contains(QStringLiteral("номер")) ||
                                           (h.startsWith(QStringLiteral("№")) && h.contains(QStringLiteral("замечан")));
                if (h.startsWith(QStringLiteral("дата")) || h.startsWith(QStringLiteral("срок")) || h.startsWith(QStringLiteral("статус"))) continue;
                if (found.num < 0 && numberHeading) found.num = c;
                else if (found.sec < 0 && (h.contains("раздел") || h.contains("том") || h.contains("шифр") || h.contains("марка") || h.contains("лист"))) found.sec = c;
                else if (found.norm < 0 && (h.contains("норм") || h.contains("основан") || h.contains("пункт") || h.contains("ссылк"))) found.norm = c;
                else if (found.resp < 0 && (h.contains("ответ") || h.contains("устранен") || h.contains("принят") || h.contains("мероприят"))) found.resp = c;
                else if (found.text < 0 && (h.contains("замечан") || h.contains("содержан") || h.contains("суть") || h.contains("текст") || h.contains("вопрос") || h.contains("comment") || h.contains("remark"))) found.text = c;
            }
            if (found.text >= 0) {
                cols = found;
                cols.width = int(row.size());
                firstRow = rIdx + 1;
                currentSection.clear();
            }
        }
        if (cols.text < 0) {
            if (openTable.text < 0 || rowsArr.isEmpty() || rowsArr.first().toArray().size() != openTable.width) return;
            cols = openTable;
        }
        openTable = cols;

        for (int rIdx = firstRow; rIdx < rowsArr.size(); ++rIdx) {
            const QJsonArray row = rowsArr[rIdx].toArray();
            auto cellAt = [&](int idx) -> QString {
                return (idx >= 0 && idx < row.size()) ? row[idx].toString().simplified() : QString();
            };
            int filled = 0, columnNumbers = 0;
            for (int c = 0; c < row.size(); ++c) {
                const QString v = cellAt(c);
                filled += !v.isEmpty();
                columnNumbers += v == QString::number(c + 1);
            }
            if (filled == 0 || (filled > 1 && columnNumbers == filled)) continue; // empty row, or "1 2 3 4" under the header

            const QString txt = cellAt(cols.text);
            const QString num = cellAt(cols.num);
            const QString sec = cellAt(cols.sec);
            // A heading of a section over the remarks: one cell, or one text repeated over merged cells
            bool heading = filled == 1 && (txt.isEmpty() || cols.num >= 0) && num.isEmpty() == false && num.contains(QRegularExpression(QStringLiteral("\\p{L}{2}")));
            if (filled > 1 && row.size() > 1) {
                bool same = true;
                for (int c = 1; c < row.size(); ++c) same = same && cellAt(c) == cellAt(0);
                heading = heading || same;
            }
            if (heading || (filled == 1 && !sec.isEmpty())) {
                currentSection = heading ? cellAt(0).isEmpty() ? num : cellAt(0) : sec;
                continue;
            }
            if (txt.isEmpty()) {
                rowsWithoutText << (num.isEmpty() ? QStringLiteral("строка %1").arg(rIdx + 1) : num);
                continue;
            }
            if (linesAreRows && num.isEmpty() && cols.num >= 0 && !remarks.isEmpty() && rIdx > 0) { // the next printed line of the same cell
                QJsonObject last = remarks.last().toObject();
                last.insert("text", last.value("text").toString() + QLatin1Char(' ') + txt);
                if (cellAt(cols.norm).isEmpty()) last.insert("norm_ref", extractNorms(last.value("text").toString()));
                const QString more = cellAt(cols.resp);
                if (!more.isEmpty()) last.insert("existing_response", (last.value("existing_response").toString() + QLatin1Char(' ') + more).trimmed());
                remarks.replace(remarks.size() - 1, last);
                continue;
            }

            QJsonObject item{
                {"index", remarks.size() + 1},
                {"remark_num", !num.isEmpty() ? num : cols.num < 0 ? QString::number(remarks.size() + 1) : QStringLiteral("б/н")},
                {"norm_ref", !cellAt(cols.norm).isEmpty() ? cellAt(cols.norm) : extractNorms(txt)},
                {"text", txt},
                {"existing_response", cellAt(cols.resp)}
            };
            if (num.isEmpty() && cols.num >= 0) ++withoutNumber;
            if (!sec.isEmpty()) {
                currentSection = sec;
                item.insert("section_hint", sec);
            } else if (!currentSection.isEmpty()) {
                // The section goes on from above, the sheet belongs to the remark it was written for.
                item.insert("section_hint", QString(currentSection).remove(kSheetPart).trimmed());
                item.insert("section_inherited", true);
            } else {
                item.insert("section_hint", extractSectionHint(txt));
            }
            remarks.append(item);
        }
    };

    const QString remarksFile = args.value("file_path").toString().trimmed();
    if (r.contains("tables")) {
        for (const QJsonValue &tv : r.value("tables").toArray()) parseTableRows(tv.toArray(), false);
        if (!remarks.isEmpty()) parseMode = QStringLiteral("docx_table");
    } else if (r.contains("sheets")) {
        for (const QJsonValue &sv : r.value("sheets").toArray()) {
            openTable = RemarkColumns();
            parseTableRows(sv.toObject().value("rows").toArray(), false);
        }
        if (!remarks.isEmpty()) parseMode = QStringLiteral("xlsx_table");
    } else if (r.value("format").toString() == QLatin1String("pdf") && QFileInfo::exists(remarksFile)) {
        AiPdfReadRequest pdfReq;
        pdfReq.filePath = remarksFile;
        pdfReq.enableOcr = false;
        AiPdfReadResult pdf;
        if (AiPdfDocumentReader::readPdf(pdfReq, pdf)) {
            for (const AiPdfPageContent &page : std::as_const(pdf.pages)) {
                for (const QJsonValue &tv : page.structuredTables) parseTableRows(tv.toObject().value("rows").toArray(), true);
            }
        }
        if (!remarks.isEmpty()) parseMode = QStringLiteral("pdf_table");
    }

    // Collect full raw text for Strategy 2 (numbered paragraphs from PDF / DOC / DOCX / TXT)
    QStringList allLines;
    if (r.contains("ordered_blocks")) { // with the automatic numbers of Word lists
        for (const QJsonValue &bv : r.value("ordered_blocks").toArray()) {
            const QJsonObject blk = bv.toObject();
            if (blk.value("type").toString() != QLatin1String("paragraph")) continue;
            const QString number = blk.value("number").toString();
            QStringList lines = blk.value("text").toString().split('\n');
            if (!number.isEmpty()) lines.first().prepend(number + QLatin1Char(' '));
            allLines += lines;
        }
    } else if (r.contains("paragraphs")) {
        for (const QJsonValue &pv : r.value("paragraphs").toArray()) {
            allLines.append(pv.toString());
        }
    } else if (r.contains("pages")) {
        for (const QJsonValue &pgv : r.value("pages").toArray()) {
            const QString pt = pgv.toObject().value("text").toString();
            for (const QString &ln : pt.split('\n')) allLines.append(ln);
        }
    } else if (r.contains("text")) {
        for (const QString &ln : r.value("text").toString().split('\n')) allLines.append(ln);
    }

    const QJsonArray tableRemarks = remarks;
    if (!allLines.isEmpty()) {
        remarks = QJsonArray();
        static const QRegularExpression kSecHeaderRe(
            R"(^(?:Раздел|Том|Подраздел|Часть)\s+[\d\.]+.*$)",
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression kItemStartRe(
            R"(^\s*(?:(?:Замечание|Пункт|П\.)\s*№?\s*)?(\d+(?:\.\d+){0,3})(?:\s*([\.\):])\s*(?=\D)|\s*([—–\-])\s+|\s+(?=\p{Lu}))(.+)$)",
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression kUpperStart(QStringLiteral("^\\p{Lu}"));
        static const QRegularExpression kDate(QStringLiteral("^\\d{1,2}\\.\\d{2}\\.\\d{4}$"));

        currentSection.clear();
        bool curBracket = false; // the current remark is numbered as "1)"
        QString curNum;
        QString curText;

        auto flushItem = [&]() {
            const QString cleaned = curText.simplified();
            if (!curNum.isEmpty() && !cleaned.isEmpty()) {
                const QString secHint = currentSection.isEmpty() ? extractSectionHint(cleaned) : currentSection;
                remarks.append(QJsonObject{
                    {"index", remarks.size() + 1},
                    {"remark_num", curNum},
                    {"section_hint", secHint},
                    {"norm_ref", extractNorms(cleaned)},
                    {"text", cleaned},
                    {"existing_response", QString()}
                });
            }
            curNum.clear();
            curText.clear();
        };

        for (const QString &rawLine : allLines) {
            const QString line = rawLine.trimmed();
            if (line.isEmpty()) continue;

            if (kSecHeaderRe.match(line).hasMatch() && line.size() < 160) {
                flushItem();
                currentSection = line.left(120);
                continue;
            }

            const auto m = kItemStartRe.match(line);
            if (m.hasMatch()) {
                const QString candNum = m.captured(1);
                const QString mark = m.captured(2) + m.captured(3), candBody = m.captured(4).trimmed();
                const int top = candNum.section(QLatin1Char('.'), 0, 0).toInt(), lastTop = curNum.section(QLatin1Char('.'), 0, 0).toInt();
                // "2 Не указана ...": a number without a dot must go on from the last one, or it is a piece of the text.
                const bool goesOn = kUpperStart.match(candBody).hasMatch() && (curNum.isEmpty() || top == lastTop + 1 || (top == lastTop && candNum != curNum));
                const bool nested = mark == QLatin1String(")") && !curNum.isEmpty() && !curBracket; // "1) 2)" inside a remark
                if (!candBody.isEmpty() && !kDate.match(candNum).hasMatch() && !nested && (!mark.isEmpty() ? candNum.size() <= 11 : goesOn)) {
                    flushItem();
                    curNum = candNum;
                    curText = candBody;
                    curBracket = mark == QLatin1String(")");
                    continue;
                }
            }

            if (!curNum.isEmpty()) {
                curText += QStringLiteral(" ") + line;
            }
        }
        flushItem();
        if (!tableRemarks.isEmpty()) {
            QJsonArray merged = tableRemarks;
            if (parseMode == QLatin1String("pdf_table")) { // the page text repeats the tables and holds the rows that fell out of them
                QStringList inTable, inText, added;
                for (const QJsonValue &v : tableRemarks) inTable << v.toObject().value("remark_num").toString();
                for (const QJsonValue &v : std::as_const(remarks)) inText << v.toObject().value("remark_num").toString();
                const bool sameList = inText.size() > inTable.size() &&
                    std::all_of(inTable.cbegin(), inTable.cend(), [&](const QString &n) { return inText.count(n) == 1; });
                if (sameList) {
                    merged = QJsonArray();
                    for (int k = 0; k < inText.size(); ++k) {
                        const int at = int(inTable.indexOf(inText.at(k)));
                        QJsonObject o = at >= 0 ? tableRemarks.at(at).toObject() : remarks.at(k).toObject();
                        o.insert("index", k + 1);
                        if (at < 0) added << inText.at(k);
                        merged.append(o);
                    }
                    warnings << QStringLiteral("Строки %1 не вошли в распознанную таблицу и взяты из текста страницы: раздел в них может стоять перед текстом замечания.").arg(added.join(QStringLiteral(", ")));
                }
                if (inText.size() <= inTable.size() || sameList) remarks = QJsonArray();
            }
            if (!remarks.isEmpty()) {
                warnings << QStringLiteral("Замечания взяты из таблицы. Кроме неё в тексте есть нумерованные абзацы (%1): в список они не вошли, проверьте raw_text_preview.").arg(remarks.size());
            }
            remarks = merged;
        } else if (!remarks.isEmpty()) {
            parseMode = QStringLiteral("numbered_text");
        }
    }

    const int totalFound = int(remarks.size());
    QHash<QString, int> numberUse;
    QStringList repeated;
    for (const QJsonValue &rv : std::as_const(remarks)) {
        const QString n = rv.toObject().value("remark_num").toString();
        if (++numberUse[n] == 2 && n != QStringLiteral("б/н")) repeated << n;
    }
    if (firstRemark > 1 || totalFound > maxRemarks) {
        QJsonArray part;
        for (int k = firstRemark - 1; k < totalFound && part.size() < maxRemarks; ++k) part.append(remarks.at(k));
        remarks = part;
    }
    const bool cut = remarks.size() < totalFound;
    const bool notWhole = r.value("truncated").toBool(false);
    if (cut) {
        warnings << QStringLiteral("Найдено замечаний: %1, выдано %2, начиная с %3-го. Остальные получите повторным вызовом с first_remark.").arg(totalFound).arg(remarks.size()).arg(firstRemark);
    }
    if (notWhole) warnings << QStringLiteral("Документ прочитан не полностью: замечания из непрочитанной части в список не вошли.");
    if (totalFound == 0) {
        warnings << (allLines.join(QString()).trimmed().isEmpty()
            ? QStringLiteral("В документе нет читаемого текста (вероятно, скан): замечания не извлечены. Это не означает, что замечаний нет.")
            : QStringLiteral("Нумерованные замечания или таблица замечаний не распознаны. Это не означает, что замечаний нет: проверьте raw_text_preview."));
    }
    if (r.value("scanned_pages_processed").toInt() > 0 && totalFound > 0) {
        warnings << QStringLiteral("В документе есть страницы без текстового слоя (%1): замечания с них могли не войти в список или распознаны неточно.").arg(r.value("scanned_pages_processed").toInt());
    }
    if (!rowsWithoutText.isEmpty()) warnings << QStringLiteral("Строки таблицы без текста замечания пропущены: %1.").arg(rowsWithoutText.join(QStringLiteral(", ")));
    if (withoutNumber > 0) warnings << QStringLiteral("Замечаний без номера: %1, они отмечены «б/н».").arg(withoutNumber);
    if (!repeated.isEmpty()) warnings << QStringLiteral("Номера повторяются: %1. Различайте замечания по полю index и разделу.").arg(repeated.join(QStringLiteral(", ")));

    QString rawPreview = allLines.join(QStringLiteral("\n"));
    if (rawPreview.size() > 14000) rawPreview = rawPreview.left(14000) + QStringLiteral("\n...[обрезано]");

    QJsonObject out{
        {"plot_id", r.value("plot_id").toInt(0)},
        {"source_title", r.value("title").toString()},
        {"format", r.value("format").toString()},
        {"parse_mode", parseMode.isEmpty() ? QStringLiteral("raw_text_only") : parseMode},
        {"remarks_count", remarks.size()},
        {"total_remarks_found", totalFound},
        {"remarks", remarks},
        {"raw_text_preview", rawPreview},
        {"truncated", notWhole || cut}
    };
    if (!warnings.isEmpty()) out.insert("warnings", QJsonArray::fromStringList(warnings));
    if (r.contains("total_pages")) out.insert("total_pages", r.value("total_pages"));
    if (r.contains("is_scanned")) out.insert("is_scanned", r.value("is_scanned"));
    return makeOk(out);
}

QJsonObject AiCadOfficeEngine::buildExpertiseResponseDocx(const QJsonObject &args)
{
    const QJsonArray remarks = args.value("remarks").toArray();
    if (remarks.isEmpty()) {
        return makeError("Параметр remarks (массив ответов на замечания) обязателен и не может быть пустым.");
    }

    const QString title = args.value("title").toString(QStringLiteral("Сводная таблица ответов на замечания экспертизы")).trimmed();
    const QString expertiseName = args.value("expertise_name").toString().trimmed();
    AiWordStampFields stampFields;
    QString stampErr;
    if (!AiWordStampFields::resolveFromArgs(args, stampFields, &stampErr)) {
        return makeError(stampErr);
    }
    const QString objectName = stampFields.projectName;
    const QString cipher = stampFields.code;
    const QString letterRef = args.value("letter_ref").toString().trimmed();
    const QString gipName = args.value("gip_name").toString().trimmed();
    const bool alsoXlsx = args.value("also_build_xlsx").toBool(false);

    bool includeStatus = false;
    for (const QJsonValue &rv : remarks) {
        if (!rv.toObject().value("status").toString().trimmed().isEmpty()) {
            includeStatus = true;
            break;
        }
    }

    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    QString outPath = args.value("output_path").toString().trimmed();
    if (outPath.isEmpty()) {
        QString slug = cipher.isEmpty() ? QStringLiteral("expertise_answers") : cipher;
        slug.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
        while (slug.contains(QStringLiteral("__"))) slug.replace(QStringLiteral("__"), QStringLiteral("_"));
        outPath = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, defaultTempDir())
                + QStringLiteral("%1_ответы_%2.docx").arg(slug, uid);
    }

    QStringList headers = {
        QStringLiteral("№ п/п"),
        QStringLiteral("Раздел / Том"),
        QStringLiteral("Содержание замечания экспертизы"),
        QStringLiteral("Ответ проектировщика (принятые меры)"),
        QStringLiteral("Внесённые изменения (шифр / листы)"),
        QStringLiteral("Исполнитель")
    };
    QList<int> colWidthsTwips = {900, 1700, 4400, 4600, 2200, 1600}; // Sum = 15400 twips (~271 mm on A4 Landscape)
    if (includeStatus) {
        headers.append(QStringLiteral("Статус"));
        colWidthsTwips = {800, 1500, 4000, 4200, 2000, 1500, 1400};
    }

    const QString expertiseHeaderFill = WordOoxml::normalizeHexColor(args.value("header_fill").toString(), true);

    auto makeParagraphXml = [](const QString &text, bool bold, int halfPt, const QString &align = QStringLiteral("left"),
                               int spaceBefore = 40, int spaceAfter = 60, bool keepNext = false) -> QString {
        QString out;
        const QStringList lines = WordOoxml::sanitizeDocText(text).split(QChar('\n'));
        for (int i = 0; i < lines.size(); ++i) {
            // Strict ECMA-376 CT_PPr order: keepNext -> spacing -> jc
            out += QString(
                "<w:p><w:pPr>%1<w:spacing w:before=\"%2\" w:after=\"%3\" w:line=\"240\" w:lineRule=\"auto\"/><w:jc w:val=\"%4\"/></w:pPr>"
                "<w:r><w:rPr><w:rFonts w:ascii=\"Times New Roman\" w:hAnsi=\"Times New Roman\" w:cs=\"Times New Roman\"/>"
                "%5<w:sz w:val=\"%6\"/><w:szCs w:val=\"%6\"/></w:rPr>"
                "<w:t xml:space=\"preserve\">%7</w:t></w:r></w:p>")
                .arg(keepNext ? QStringLiteral("<w:keepNext/>") : QString())
                .arg(i == 0 ? spaceBefore : 20)
                .arg(i == lines.size() - 1 ? spaceAfter : 20)
                .arg(align)
                .arg(bold ? QStringLiteral("<w:b/>") : QString())
                .arg(halfPt)
                .arg(xmlEscape(lines[i]));
        }
        return out;
    };

    QString bodyXml;
    bodyXml += makeParagraphXml(title.toUpper(), true, 26, QStringLiteral("center"), 0, 100, true);
    if (!expertiseName.isEmpty()) {
        bodyXml += makeParagraphXml(QStringLiteral("Экспертный орган: %1").arg(expertiseName), true, 22, QStringLiteral("center"), 0, 60);
    }
    if (!objectName.isEmpty()) {
        bodyXml += makeParagraphXml(QStringLiteral("Объект капитального строительства: %1").arg(objectName), false, 22, QStringLiteral("left"), 40, 40);
    }
    QStringList metaLine;
    if (!cipher.isEmpty()) metaLine << QStringLiteral("Шифр: %1").arg(cipher);
    if (!letterRef.isEmpty()) metaLine << QStringLiteral("Основание: %1").arg(letterRef);
    metaLine << QStringLiteral("Дата формирования: %1").arg(QDate::currentDate().toString("dd.MM.yyyy"));
    bodyXml += makeParagraphXml(metaLine.join(QStringLiteral("   |   ")), false, 20, QStringLiteral("left"), 20, 140);

    // Build table with repeating header (<w:tblHeader/>) and <w:cantSplit/> rows
    // Strict ECMA-376 CT_TblPr order: tblW -> tblBorders -> tblLayout -> tblCellMar
    bodyXml += "<w:tbl><w:tblPr>"
               "<w:tblW w:w=\"15400\" w:type=\"dxa\"/>"
               "<w:tblBorders>"
               "<w:top w:val=\"single\" w:sz=\"8\" w:space=\"0\" w:color=\"000000\"/>"
               "<w:left w:val=\"single\" w:sz=\"8\" w:space=\"0\" w:color=\"000000\"/>"
               "<w:bottom w:val=\"single\" w:sz=\"8\" w:space=\"0\" w:color=\"000000\"/>"
               "<w:right w:val=\"single\" w:sz=\"8\" w:space=\"0\" w:color=\"000000\"/>"
               "<w:insideH w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"000000\"/>"
               "<w:insideV w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"000000\"/>"
               "</w:tblBorders>"
               "<w:tblLayout w:type=\"fixed\"/>"
               "<w:tblCellMar>"
               "<w:top w:w=\"70\" w:type=\"dxa\"/><w:left w:w=\"90\" w:type=\"dxa\"/>"
               "<w:bottom w:w=\"70\" w:type=\"dxa\"/><w:right w:w=\"90\" w:type=\"dxa\"/>"
               "</w:tblCellMar>"
               "</w:tblPr><w:tblGrid>";
    for (int w : colWidthsTwips) {
        bodyXml += QString("<w:gridCol w:w=\"%1\"/>").arg(w);
    }
    bodyXml += "</w:tblGrid>";

    // Header row (GOST white background by default + crisp 1pt divider below; optional header_fill)
    // Strict ECMA-376 CT_TcPr order: tcW -> tcBorders -> shd -> vAlign
    const QString hdrShdXml = !expertiseHeaderFill.isEmpty()
        ? QStringLiteral("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"%1\"/>").arg(xmlEscape(expertiseHeaderFill))
        : QString();
    bodyXml += "<w:tr><w:trPr><w:tblHeader/><w:cantSplit/></w:trPr>";
    for (int c = 0; c < headers.size(); ++c) {
        bodyXml += QString("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/>"
                           "<w:tcBorders><w:bottom w:val=\"single\" w:sz=\"8\" w:space=\"0\" w:color=\"000000\"/></w:tcBorders>"
                           "%2<w:vAlign w:val=\"center\"/></w:tcPr>%3</w:tc>")
                       .arg(colWidthsTwips[c])
                       .arg(hdrShdXml)
                       .arg(makeParagraphXml(headers[c], true, 20, QStringLiteral("center"), 20, 20, !remarks.isEmpty()));
    }
    bodyXml += "</w:tr>";

    // Data rows (and mirror for optional XLSX export)
    QJsonArray xlsxRows;
    QStringList unanswered, withoutRemark, repeatedNumbers, sectionFromAbove;
    QHash<QString, int> numberUse;
    int idx = 0;
    for (const QJsonValue &rv : remarks) {
        ++idx;
        const QJsonObject ro = rv.toObject();
        const QString num = !ro.value("remark_num").toVariant().toString().trimmed().isEmpty()
            ? ro.value("remark_num").toVariant().toString().trimmed()
            : (!ro.value("num").toVariant().toString().trimmed().isEmpty()
                   ? ro.value("num").toVariant().toString().trimmed()
                   : QString::number(idx));
        // Rows of parse_expertise_remarks are accepted as they are. A section taken from the row above is not printed as a fact.
        QString sec = ro.value("section").toString().trimmed();
        if (sec.isEmpty() && !ro.value("section_hint").toString().trimmed().isEmpty()) {
            if (ro.value("section_inherited").toBool()) sectionFromAbove.append(num);
            else sec = ro.value("section_hint").toString().trimmed();
        }
        if (++numberUse[num] == 2 && num != QStringLiteral("б/н")) repeatedNumbers.append(num);
        QString remText = ro.value("remark_text").toString(ro.value("text").toString()).trimmed();
        const QString normRef = ro.value("norm_ref").toString().trimmed();
        if (!normRef.isEmpty() && !remText.contains(normRef, Qt::CaseInsensitive)) {
            remText += QStringLiteral("\n(Основание: %1)").arg(normRef);
        }
        const QString respText = ro.value("response_text").toString(ro.value("existing_response").toString()).trimmed();
        const QString changed = ro.value("changed_sheets").toString().trimmed();
        const QString exec = ro.value("executor").toString().trimmed();
        const QString st = ro.value("status").toString().trimmed();

        QStringList cells = {num, sec, remText, respText, changed, exec};
        if (includeStatus) cells.append(st);
        if (respText.isEmpty()) unanswered.append(num);
        else if (remText.isEmpty()) withoutRemark.append(num);

        QJsonArray xRow;
        for (const QString &s : cells) xRow.append(s);
        xlsxRows.append(xRow);

        bodyXml += "<w:tr><w:trPr><w:cantSplit/></w:trPr>";
        for (int c = 0; c < cells.size(); ++c) {
            const bool centerCell = (c == 0) || (includeStatus && c == cells.size() - 1 && cells[c].size() <= 20);
            const QString align = centerCell ? QStringLiteral("center") : QStringLiteral("left");
            bodyXml += QString("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/><w:vAlign w:val=\"top\"/></w:tcPr>%2</w:tc>")
                           .arg(colWidthsTwips[c])
                           .arg(makeParagraphXml(cells[c], false, 20, align, 20, 20));
        }
        bodyXml += "</w:tr>";
    }
    bodyXml += "</w:tbl>";

    // Signature footer block
    bodyXml += makeParagraphXml(QStringLiteral(""), false, 20, QStringLiteral("left"), 120, 60);
    bodyXml += makeParagraphXml(
        QStringLiteral("Главный инженер проекта   _______________________   %1        «___» ____________ %2 г.")
            .arg(gipName.isEmpty() ? QStringLiteral("/ _____________________ /") : (QStringLiteral("/ ") + gipName + QStringLiteral(" /")))
            .arg(QDate::currentDate().year()),
        false, 22, QStringLiteral("left"), 80, 40);

    // Landscape A4 section (w=16838, h=11906 twips, margins 12mm/10mm)
    const QByteArray documentXml = QString(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:body>%1"
        "<w:sectPr><w:pgSz w:w=\"16838\" w:h=\"11906\" w:orient=\"landscape\"/>"
        "<w:pgMar w:top=\"720\" w:right=\"720\" w:bottom=\"720\" w:left=\"720\"/></w:sectPr>"
        "</w:body></w:document>").arg(bodyXml).toUtf8();

    const QByteArray contentTypesXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "</Types>";

    const QByteArray relsXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "</Relationships>";

    const QList<QPair<QString, QByteArray>> entries = {
        {"[Content_Types].xml", contentTypesXml},
        {"_rels/.rels", relsXml},
        {"word/document.xml", documentXml}
    };

    if (!writeStoreZip(outPath, entries)) {
        return makeError(QString("Не удалось записать .docx файл ответов на замечания: %1").arg(outPath));
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"remarks_written", remarks.size()},
        {"orientation", QStringLiteral("A4 landscape")},
        {"generated", true}
    };
    QJsonArray notes;
    if (!unanswered.isEmpty()) {
        notes.append(QStringLiteral("Нет ответа на замечания: %1. Ячейка ответа в таблице пустая.").arg(unanswered.join(QStringLiteral(", "))));
    }
    if (!withoutRemark.isEmpty()) {
        notes.append(QStringLiteral("Нет текста замечания для ответов: %1.").arg(withoutRemark.join(QStringLiteral(", "))));
    }
    if (!repeatedNumbers.isEmpty()) {
        notes.append(QStringLiteral("Номера замечаний повторяются: %1. В таблицу внесены все строки.").arg(repeatedNumbers.join(QStringLiteral(", "))));
    }
    if (!sectionFromAbove.isEmpty()) {
        notes.append(QStringLiteral("Раздел не указан в самом замечании, ячейка оставлена пустой: %1.").arg(sectionFromAbove.join(QStringLiteral(", "))));
    }
    if (!notes.isEmpty()) res.insert("warnings", notes);
    int emptyRemarks = 0;
    for (const QJsonValue &rv : remarks) {
        const QJsonObject ro = rv.toObject();
        if (ro.value("remark_text").toString(ro.value("text").toString()).trimmed().isEmpty() &&
            ro.value("response_text").toString(ro.value("existing_response").toString()).trimmed().isEmpty()) {
            ++emptyRemarks;
        }
    }
    if (emptyRemarks > 0) {
        res.insert("warning", QStringLiteral("ВНИМАНИЕ: %1 из %2 строк remarks оказались пустыми! Передавайте в каждом элементе remarks поля: remark_num, section, remark_text, norm_ref, response_text, changed_sheets.")
                                  .arg(emptyRemarks).arg(remarks.size()));
    }

    if (alsoXlsx) {
        QJsonArray xHdrs;
        for (const QString &h : headers) xHdrs.append(h);
        QString xlsxPath = outPath;
        if (xlsxPath.endsWith(QStringLiteral(".docx"), Qt::CaseInsensitive)) {
            xlsxPath.chop(5);
        }
        const QString base = xlsxPath;
        xlsxPath += QStringLiteral(".xlsx");
        for (int n = 2; QFileInfo::exists(xlsxPath); ++n) xlsxPath = QStringLiteral("%1_%2.xlsx").arg(base).arg(n); // not named by the user: nothing is replaced
        const QJsonObject xRes = buildGostXlsx(QJsonObject{
            {"sheet_name", QStringLiteral("Ответы на замечания")},
            {"title", title},
            {"project_name", objectName},
            {"code", cipher},
            {"headers", xHdrs},
            {"rows", xlsxRows},
            {"output_path", xlsxPath}
        });
        if (xRes.value("ok").toBool()) {
            res.insert("xlsx_output_path", xRes.value("result").toObject().value("output_path"));
        } else {
            notes.append(QStringLiteral("Таблица Excel не создана: %1").arg(xRes.value("error").toString()));
            res.insert("warnings", notes);
        }
    }

    QJsonObject upArgs = args;
    if (!upArgs.contains("project_id") && upArgs.value("upload_project_id").toInt(0) > 0) {
        upArgs.insert("project_id", upArgs.value("upload_project_id").toInt());
    }
    if (upArgs.value("name").toString().trimmed().isEmpty() && !upArgs.value("name_bottom").toString().trimmed().isEmpty()) {
        upArgs.insert("name", upArgs.value("name_bottom").toString().trimmed());
    }
    if (upArgs.value("project_id").toInt(0) > 0 && !upArgs.value("_no_db_upload").toBool(false)) {
        const QJsonObject uploadInfo = uploadAndApplyMetadata(outPath, upArgs);
        for (auto it = uploadInfo.constBegin(); it != uploadInfo.constEnd(); ++it) {
            res.insert(it.key(), it.value());
        }
    } else {
        res.insert("uploaded", false);
    }
    return makeOk(res);
}

// ── Pure document-tree & versioning helpers + Host Bridge forwarders ─────────

namespace {

QString nextVersionTokenPure(const QString &ver, const QDate &today)
{
    const QString trimmed = ver.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("1");
    }
    static const QRegularExpression digitsRe(QStringLiteral("^\\d+$"));
    if (digitsRe.match(trimmed).hasMatch()) {
        return QString::number(trimmed.toInt() + 1);
    }
    if (trimmed.length() == 1) {
        static const QRegularExpression letterRe(QStringLiteral("^[A-Za-zА-Яа-я]$"));
        if (letterRe.match(trimmed).hasMatch()) {
            return QString(QChar(trimmed[0].unicode() + 1));
        }
    }
    static const QStringList kDateFormats = {
        QStringLiteral("dd.MM.yy"), QStringLiteral("dd.MM.yyyy"), QStringLiteral("yyyy-MM-dd")
    };
    for (const QString &fmt : kDateFormats) {
        if (QDate::fromString(trimmed, fmt).isValid()) {
            return today.toString(QStringLiteral("dd.MM.yy"));
        }
    }
    return QStringLiteral("0");
}

} // namespace

bool AiCadOfficeEngine::isExtensionCompatibleWithFileMasks(const QString &extLower,
                                                           const QString &fileMasksQt,
                                                           const QString &defaultExt)
{
    QString ext = extLower.trimmed().toLower();
    while (ext.startsWith(QLatin1Char('.'))) ext.remove(0, 1);
    if (ext.isEmpty()) return true;

    const QString masks = fileMasksQt.trimmed().toLower();
    if (masks.isEmpty() || masks.contains(QStringLiteral("*.*")) || masks == QStringLiteral("*")) {
        return true;
    }

    QSet<QString> allowed;
    static const QRegularExpression maskTokenRe(QStringLiteral("\\*\\.([a-z0-9_+-]+)"));
    auto it = maskTokenRe.globalMatch(masks);
    while (it.hasNext()) {
        allowed.insert(it.next().captured(1).toLower());
    }
    QString def = defaultExt.trimmed().toLower();
    while (def.startsWith(QLatin1Char('.'))) def.remove(0, 1);
    if (!def.isEmpty() && def != QStringLiteral("*")) {
        allowed.insert(def);
    }
    if (allowed.isEmpty()) {
        return true;
    }

    if (allowed.contains(ext)) return true;
    if (ext == QLatin1String("docx") && allowed.contains(QStringLiteral("doc"))) return true;
    if (ext == QLatin1String("xlsx") && allowed.contains(QStringLiteral("xls"))) return true;
    if (ext == QLatin1String("dxf") && allowed.contains(QStringLiteral("dwg"))) return true;
    return false;
}

bool AiCadOfficeEngine::isTreeBranchAllowedForProject(int rootTreeNameId,
                                                      int projectTreeNameId,
                                                      int actualUserGroupId,
                                                      const QList<int> &projectUserGroups,
                                                      bool anyHidden,
                                                      bool canExists,
                                                      int actualRights,
                                                      int loadNA,
                                                      int actualFileTypeId,
                                                      QString *reasonOut)
{
    if (rootTreeNameId != projectTreeNameId) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("относится к другому дереву документов (#%1 != #%2)")
                             .arg(rootTreeNameId)
                             .arg(projectTreeNameId);
        }
        return false;
    }
    if (anyHidden) {
        if (reasonOut) *reasonOut = QStringLiteral("ветка скрыта в дереве документов");
        return false;
    }
    if (actualUserGroupId != 0 && !projectUserGroups.contains(actualUserGroupId)) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("раздел (группа #%1) отключён в настройках дерева этого проекта")
                             .arg(actualUserGroupId);
        }
        return false;
    }
    if (!canExists) {
        if (reasonOut) *reasonOut = QStringLiteral("является группой/контейнером, в неё нельзя помещать документы — выберите дочерний подраздел");
        return false;
    }
    if (actualRights < 2) {
        if (reasonOut) *reasonOut = QStringLiteral("у текущего пользователя нет прав на запись в эту ветку дерева");
        return false;
    }
    if (loadNA > 0) {
        if (reasonOut) *reasonOut = QStringLiteral("загрузка файлов в эту ветку запрещена настройками дерева");
        return false;
    }
    if (actualFileTypeId == -1) {
        if (reasonOut) *reasonOut = QStringLiteral("для этой ветки не задан тип файлов");
        return false;
    }
    return true;
}

AiNextVersionInfo AiCadOfficeEngine::computeNextDocumentVersion(const QString &latestVersionInt,
                                                                const QString &latestVersionExt,
                                                                bool latestWasSent,
                                                                bool isXrefGroup,
                                                                int minExtVerLen,
                                                                const QDate &today)
{
    AiNextVersionInfo info;
    const QDate effDate = today.isValid() ? today : QDate::currentDate();
    if (isXrefGroup) {
        const QString d = effDate.toString(QStringLiteral("dd.MM.yy"));
        info.versionInt = d;
        info.versionExt = d;
        return info;
    }

    info.versionInt = nextVersionTokenPure(latestVersionInt, effDate);
    if (latestWasSent) {
        info.versionExt = nextVersionTokenPure(latestVersionExt, effDate);
    } else {
        info.versionExt = latestVersionExt.trimmed();
        if (info.versionExt.isEmpty()) {
            info.versionExt = QStringLiteral("0");
        }
    }
    if (minExtVerLen > 0) {
        while (info.versionExt.length() < minExtVerLen) {
            info.versionExt.prepend(QLatin1Char('0'));
        }
    }
    return info;
}

bool AiCadOfficeEngine::isLeafInProjectTree(int projectId, int typeId, int *leafRootTreeNameIdOut)
{
    return AiHostRegistry::host()->isLeafInProjectTree(projectId, typeId, leafRootTreeNameIdOut);
}

bool AiCadOfficeEngine::validateTreeLeafForProject(int projectId,
                                                   int typeId,
                                                   QString *treePathOut,
                                                   QString *errorOut)
{
    return AiHostRegistry::host()->validateTreeLeafForProject(projectId, typeId, treePathOut, errorOut);
}

bool AiCadOfficeEngine::resolveTreeLeafByNameForProject(int projectId,
                                                        const QString &leafHint,
                                                        const QString &extLower,
                                                        int *typeIdOut,
                                                        QString *treePathOut,
                                                        QString *errorOut)
{
    return AiHostRegistry::host()->resolveTreeLeafByNameForProject(
        projectId, leafHint, extLower, typeIdOut, treePathOut, errorOut);
}

QString AiCadOfficeEngine::resolveTreeLeafPath(int typeId)
{
    return AiHostRegistry::host()->resolveTreeLeafPath(typeId);
}

QJsonObject AiCadOfficeEngine::uploadAndApplyMetadata(const QString &filePath, const QJsonObject &args)
{
    if (AiPrivacyShield::isLocalPilotProfile() || args.value(QStringLiteral("_no_db_upload")).toBool(false)) {
        return QJsonObject{
            {QStringLiteral("uploaded"), false},
            {QStringLiteral("upload_blocked_by_policy"), AiPrivacyShield::isLocalPilotProfile()}
        };
    }
    return AiHostRegistry::host()->uploadDocument(filePath, args);
}

QJsonObject AiCadOfficeEngine::createDocumentNewVersion(int plotId,
                                                        const QString &filePath,
                                                        const QString &versionIntOverride,
                                                        const QString &versionExtOverride,
                                                        const QString &comment,
                                                        int reason)
{
    if (AiPrivacyShield::isLocalPilotProfile()) {
        return QJsonObject{
            {QStringLiteral("uploaded"), false},
            {QStringLiteral("upload_blocked_by_policy"), true}
        };
    }
    return AiHostRegistry::host()->createDocumentVersion(
        plotId, filePath, versionIntOverride, versionExtOverride, comment, reason);
}

namespace {

QString classifyMech3dBackendKind(const QString &exePath)
{
    const QString fnLow = QFileInfo(exePath).fileName().toLower();
    if (fnLow.contains(QLatin1String("freecad"))) {
        return QStringLiteral("freecad_cli");
    }
    if (fnLow.contains(QLatin1String("occt")) ||
        fnLow.contains(QLatin1String("opencascade")) ||
        fnLow.contains(QLatin1String("drawexe"))) {
        return QStringLiteral("occt_cli");
    }
    if (fnLow.contains(QLatin1String("build123d"))) {
        return QStringLiteral("build123d_python");
    }
    if (fnLow.contains(QLatin1String("cadquery"))) {
        return QStringLiteral("cadquery_python");
    }
    return QStringLiteral("custom_cli");
}

QString probePythonBrepModule(const QString &pythonExe, int timeoutMs = 2500)
{
    QProcess p;
    p.start(pythonExe, {
        QStringLiteral("-c"),
        QStringLiteral("import importlib.util as u; "
                       "print('build123d' if u.find_spec('build123d') else ('cadquery' if u.find_spec('cadquery') else ''))")
    });
    if (!p.waitForStarted(1000)) {
        return {};
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(500);
        return {};
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        return {};
    }
    const QString out = QString::fromUtf8(p.readAllStandardOutput()).trimmed().toLower();
    if (out == QLatin1String("build123d")) return QStringLiteral("build123d_python");
    if (out == QLatin1String("cadquery")) return QStringLiteral("cadquery_python");
    return {};
}

QByteArray freecadScriptBridgePython()
{
    return QByteArray(
        "import json, os, sys, uuid\n"
        "req_path = os.environ.get('AICORE_MECH3D_REQUEST', '')\n"
        "res_path = os.environ.get('AICORE_MECH3D_RESULT', '')\n"
        "def write_res(obj):\n"
        "    if res_path:\n"
        "        with open(res_path, 'w', encoding='utf-8') as f:\n"
        "            json.dump(obj, f, ensure_ascii=False)\n"
        "    else:\n"
        "        print(json.dumps(obj, ensure_ascii=False))\n"
        "def write_ifc4_from_parts(parts, out_ifc):\n"
        "    lines = []\n"
        "    nid = [1]\n"
        "    def add(e):\n"
        "        i = nid[0]; nid[0] += 1; lines.append(f'#{i}={e};'); return i\n"
        "    def gid():\n"
        "        alpha = '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$'\n"
        "        b = uuid.uuid4().bytes; acc = 0; bits = 0; out = []\n"
        "        for by in b:\n"
        "            acc = (acc << 8) | by; bits += 8\n"
        "            while bits >= 6 and len(out) < 22:\n"
        "                bits -= 6; out.append(alpha[(acc >> bits) & 63])\n"
        "        return ''.join(out).ljust(22, '0')\n"
        "    o = add('IFCCARTESIANPOINT((0.,0.,0.))')\n"
        "    dz = add('IFCDIRECTION((0.,0.,1.))')\n"
        "    dx = add('IFCDIRECTION((1.,0.,0.))')\n"
        "    ax = add(f'IFCAXIS2PLACEMENT3D(#{o},#{dz},#{dx})')\n"
        "    ctx = add(f\"IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-05,#{ax},$)\")\n"
        "    sctx = add(f\"IFCGEOMETRICREPRESENTATIONSUBCONTEXT('Body','Model',*,*,*,*,#{ctx},$,.MODEL_VIEW.,$)\")\n"
        "    ul = add('IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.)')\n"
        "    ua = add('IFCSIUNIT(*,.AREAUNIT.,$,.SQUARE_METRE.)')\n"
        "    uv = add('IFCSIUNIT(*,.VOLUMEUNIT.,$,.CUBIC_METRE.)')\n"
        "    ua2 = add('IFCSIUNIT(*,.PLANEANGLEUNIT.,$,.RADIAN.)')\n"
        "    units = add(f'IFCUNITASSIGNMENT((#{ul},#{ua},#{uv},#{ua2}))')\n"
        "    per = add(\"IFCPERSON($,'AiCore',$,$,$,$,$,$)\")\n"
        "    org = add(\"IFCORGANIZATION($,'AiCore B-Rep',$,$,$)\")\n"
        "    po = add(f'IFCPERSONANDORGANIZATION(#{per},#{org},$)')\n"
        "    app = add(f\"IFCAPPLICATION(#{org},'1.0','FreeCAD','FreeCAD')\")\n"
        "    oh = add(f'IFCOWNERHISTORY(#{po},#{app},$,.NOCHANGE.,$,$,$,0)')\n"
        "    proj = add(f\"IFCPROJECT('{gid()}',#{oh},'BRepModel',$,$,$,$,(#{ctx}),#{units})\")\n"
        "    sp = add(f'IFCLOCALPLACEMENT($,#{ax})')\n"
        "    site = add(f\"IFCSITE('{gid()}',#{oh},'Site',$,$,#{sp},$,$,.ELEMENT.,$,$,$,$,$)\")\n"
        "    bp = add(f'IFCLOCALPLACEMENT(#{sp},#{ax})')\n"
        "    bldg = add(f\"IFCBUILDING('{gid()}',#{oh},'Model',$,$,#{bp},$,$,.ELEMENT.,$,$,$)\")\n"
        "    lp = add(f'IFCLOCALPLACEMENT(#{bp},#{ax})')\n"
        "    st = add(f\"IFCBUILDINGSTOREY('{gid()}',#{oh},'Level 0',$,$,#{lp},$,$,.ELEMENT.,0.)\")\n"
        "    add(f\"IFCRELAGGREGATES('{gid()}',#{oh},$,$,#{proj},(#{site}))\")\n"
        "    add(f\"IFCRELAGGREGATES('{gid()}',#{oh},$,$,#{site},(#{bldg}))\")\n"
        "    add(f\"IFCRELAGGREGATES('{gid()}',#{oh},$,$,#{bldg},(#{st}))\")\n"
        "    refs = []\n"
        "    for name, shp in parts:\n"
        "        verts, tris = shp.tessellate(0.25)\n"
        "        if not verts or not tris: continue\n"
        "        pts = ','.join(f'({v.x:.4f},{v.y:.4f},{v.z:.4f})' for v in verts)\n"
        "        pl = add(f'IFCCARTESIANPOINTLIST3D(({pts}))')\n"
        "        ti = ','.join(f'({a+1},{b+1},{c+1})' for a, b, c in tris)\n"
        "        tfs = add(f'IFCTRIANGULATEDFACESET(#{pl},$,.T.,({ti}),$)')\n"
        "        sr = add(f\"IFCSHAPEREPRESENTATION(#{sctx},'Body','Tessellation',(#{tfs}))\")\n"
        "        ps = add(f'IFCPRODUCTDEFINITIONSHAPE($,$,(#{sr}))')\n"
        "        ep = add(f'IFCLOCALPLACEMENT(#{lp},#{ax})')\n"
        "        sn = str(name).replace(\"'\", \"''\")\n"
        "        el = add(f\"IFCBUILDINGELEMENTPROXY('{gid()}',#{oh},'{sn}',$,$,#{ep},#{ps},$,$)\")\n"
        "        refs.append(f'#{el}')\n"
        "    add(f\"IFCRELCONTAINEDINSPATIALSTRUCTURE('{gid()}',#{oh},$,$,({','.join(refs)}),#{st})\")\n"
        "    with open(out_ifc, 'w', encoding='utf-8') as f:\n"
        "        f.write(\"ISO-10303-21;\\nHEADER;\\nFILE_DESCRIPTION(('BRep Export'),'2;1');\\n\")\n"
        "        f.write(\"FILE_NAME('model.ifc','',('AiCore'),('AiCore'),'FreeCAD','AiCore','');\\n\")\n"
        "        f.write(\"FILE_SCHEMA(('IFC4'));\\nENDSEC;\\nDATA;\\n\" + '\\n'.join(lines) + \"\\nENDSEC;\\nEND-ISO-10303-21;\\n\")\n"
        "try:\n"
        "    with open(req_path, 'r', encoding='utf-8') as rf:\n"
        "        req = json.load(rf)\n"
        "    import FreeCAD, Part, Mesh\n"
        "    script_path = req.get('script_path', '')\n"
        "    out_dir = req.get('output_dir', os.getcwd())\n"
        "    stem = req.get('stem', 'model_3d')\n"
        "    os.makedirs(out_dir, exist_ok=True)\n"
        "    ns = {'FreeCAD': FreeCAD, 'Part': Part, 'Mesh': Mesh, 'RESULT_SHAPE': None, 'EXPORT_PARTS': []}\n"
        "    with open(script_path, 'r', encoding='utf-8') as sf:\n"
        "        code = sf.read()\n"
        "    exec(compile(code, script_path, 'exec'), ns)\n"
        "    parts = []\n"
        "    if ns.get('EXPORT_PARTS'):\n"
        "        for idx, item in enumerate(ns['EXPORT_PARTS']):\n"
        "            if isinstance(item, tuple) and len(item) >= 2:\n"
        "                parts.append((str(item[0]), item[1]))\n"
        "            else:\n"
        "                parts.append((f'Part_{idx+1}', item))\n"
        "    elif ns.get('RESULT_SHAPE') is not None:\n"
        "        parts.append((stem, ns['RESULT_SHAPE']))\n"
        "    if not parts:\n"
        "        raise RuntimeError('Script must set RESULT_SHAPE or EXPORT_PARTS')\n"
        "    doc = FreeCAD.newDocument('AiCoreBRep')\n"
        "    feats = []\n"
        "    all_shapes = []\n"
        "    for idx, (nm, sh) in enumerate(parts):\n"
        "        f = doc.addObject('Part::Feature', f'Part_{idx+1}')\n"
        "        f.Label = nm\n"
        "        f.Shape = sh\n"
        "        feats.append(f)\n"
        "        all_shapes.append(sh)\n"
        "    comp = Part.makeCompound(all_shapes) if len(all_shapes) > 1 else all_shapes[0]\n"
        "    bb = comp.BoundBox\n"
        "    files = {}\n"
        "    if req.get('export_step', True):\n"
        "        p = os.path.join(out_dir, f'{stem}.step')\n"
        "        comp.exportStep(p); files['step_path'] = p\n"
        "    if req.get('export_stl', True):\n"
        "        p = os.path.join(out_dir, f'{stem}.stl')\n"
        "        Mesh.export(feats, p); files['stl_path'] = p\n"
        "    if req.get('export_obj', False):\n"
        "        p = os.path.join(out_dir, f'{stem}.obj')\n"
        "        Mesh.export(feats, p); files['obj_path'] = p\n"
        "    if req.get('export_ifc', True):\n"
        "        p = os.path.join(out_dir, f'{stem}.ifc')\n"
        "        write_ifc4_from_parts(parts, p); files['ifc_path'] = p\n"
        "    res = {'ok': True, 'solids_count': len(getattr(comp, 'Solids', [])), 'faces_count': len(getattr(comp, 'Faces', [])),\n"
        "           'parts_count': len(parts), 'parts': [n for n, _ in parts],\n"
        "           'bbox_mm': [round(bb.XLength, 3), round(bb.YLength, 3), round(bb.ZLength, 3)],\n"
        "           'volume_mm3': round(float(getattr(comp, 'Volume', 0.0)), 3),\n"
        "           'surface_area_mm2': round(float(getattr(comp, 'Area', 0.0)), 3)}\n"
        "    res.update(files)\n"
        "    write_res(res)\n"
        "except Exception as exc:\n"
        "    write_res({'ok': False, 'error': str(exc)})\n"
        "    sys.exit(1)\n"
    );
}

QByteArray pythonBrepScriptBridge(const QString &backendKind)
{
    const bool isB123 = (backendKind == QLatin1String("build123d_python"));
    QByteArray script;
    script += "import json, os, sys, uuid\n"
              "req_path = os.environ.get('AICORE_MECH3D_REQUEST', '')\n"
              "res_path = os.environ.get('AICORE_MECH3D_RESULT', '')\n"
              "def write_res(obj):\n"
              "    if res_path:\n"
              "        with open(res_path, 'w', encoding='utf-8') as f: json.dump(obj, f, ensure_ascii=False)\n"
              "    else:\n"
              "        print(json.dumps(obj, ensure_ascii=False))\n"
              "def write_ifc4(name, verts, tris, out_ifc):\n"
              "    lines = []; nid = [1]\n"
              "    def add(e):\n"
              "        i = nid[0]; nid[0] += 1; lines.append(f'#{i}={e};'); return i\n"
              "    def gid():\n"
              "        alpha = '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$'\n"
              "        b = uuid.uuid4().bytes; acc = 0; bits = 0; out = []\n"
              "        for by in b:\n"
              "            acc = (acc << 8) | by; bits += 8\n"
              "            while bits >= 6 and len(out) < 22:\n"
              "                bits -= 6; out.append(alpha[(acc >> bits) & 63])\n"
              "        return ''.join(out).ljust(22, '0')\n"
              "    o = add('IFCCARTESIANPOINT((0.,0.,0.))'); dz = add('IFCDIRECTION((0.,0.,1.))'); dx = add('IFCDIRECTION((1.,0.,0.))')\n"
              "    ax = add(f'IFCAXIS2PLACEMENT3D(#{o},#{dz},#{dx})')\n"
              "    ctx = add(f\"IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-05,#{ax},$)\")\n"
              "    sctx = add(f\"IFCGEOMETRICREPRESENTATIONSUBCONTEXT('Body','Model',*,*,*,*,#{ctx},$,.MODEL_VIEW.,$)\")\n"
              "    ul = add('IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.)'); ua = add('IFCSIUNIT(*,.AREAUNIT.,$,.SQUARE_METRE.)')\n"
              "    uv = add('IFCSIUNIT(*,.VOLUMEUNIT.,$,.CUBIC_METRE.)'); ua2 = add('IFCSIUNIT(*,.PLANEANGLEUNIT.,$,.RADIAN.)')\n"
              "    units = add(f'IFCUNITASSIGNMENT((#{ul},#{ua},#{uv},#{ua2}))')\n"
              "    per = add(\"IFCPERSON($,'AiCore',$,$,$,$,$,$)\"); org = add(\"IFCORGANIZATION($,'AiCore B-Rep',$,$,$)\")\n"
              "    po = add(f'IFCPERSONANDORGANIZATION(#{per},#{org},$)'); app = add(f\"IFCAPPLICATION(#{org},'1.0','PythonBRep','AiCore')\")\n"
              "    oh = add(f'IFCOWNERHISTORY(#{po},#{app},$,.NOCHANGE.,$,$,$,0)')\n"
              "    proj = add(f\"IFCPROJECT('{gid()}',#{oh},'{name}',$,$,$,$,(#{ctx}),#{units})\")\n"
              "    sp = add(f'IFCLOCALPLACEMENT($,#{ax})'); site = add(f\"IFCSITE('{gid()}',#{oh},'Site',$,$,#{sp},$,$,.ELEMENT.,$,$,$,$,$)\")\n"
              "    bp = add(f'IFCLOCALPLACEMENT(#{sp},#{ax})'); bldg = add(f\"IFCBUILDING('{gid()}',#{oh},'{name}',$,$,#{bp},$,$,.ELEMENT.,$,$,$)\")\n"
              "    lp = add(f'IFCLOCALPLACEMENT(#{bp},#{ax})'); st = add(f\"IFCBUILDINGSTOREY('{gid()}',#{oh},'Level 0',$,$,#{lp},$,$,.ELEMENT.,0.)\")\n"
              "    add(f\"IFCRELAGGREGATES('{gid()}',#{oh},$,$,#{proj},(#{site}))\")\n"
              "    add(f\"IFCRELAGGREGATES('{gid()}',#{oh},$,$,#{site},(#{bldg}))\")\n"
              "    add(f\"IFCRELAGGREGATES('{gid()}',#{oh},$,$,#{bldg},(#{st}))\")\n"
              "    pts = ','.join(f'({v[0]:.4f},{v[1]:.4f},{v[2]:.4f})' for v in verts)\n"
              "    pl = add(f'IFCCARTESIANPOINTLIST3D(({pts}))')\n"
              "    ti = ','.join(f'({a+1},{b+1},{c+1})' for a, b, c in tris)\n"
              "    tfs = add(f'IFCTRIANGULATEDFACESET(#{pl},$,.T.,({ti}),$)')\n"
              "    sr = add(f\"IFCSHAPEREPRESENTATION(#{sctx},'Body','Tessellation',(#{tfs}))\")\n"
              "    ps = add(f'IFCPRODUCTDEFINITIONSHAPE($,$,(#{sr}))')\n"
              "    ep = add(f'IFCLOCALPLACEMENT(#{lp},#{ax})')\n"
              "    el = add(f\"IFCBUILDINGELEMENTPROXY('{gid()}',#{oh},'{name}',$,$,#{ep},#{ps},$,$)\")\n"
              "    add(f\"IFCRELCONTAINEDINSPATIALSTRUCTURE('{gid()}',#{oh},$,$,(#{el}),#{st})\")\n"
              "    with open(out_ifc, 'w', encoding='utf-8') as f:\n"
              "        f.write(\"ISO-10303-21;\\nHEADER;\\nFILE_DESCRIPTION(('BRep Export'),'2;1');\\nFILE_NAME('model.ifc','',('AiCore'),('AiCore'),'PythonBRep','AiCore','');\\nFILE_SCHEMA(('IFC4'));\\nENDSEC;\\nDATA;\\n\" + '\\n'.join(lines) + \"\\nENDSEC;\\nEND-ISO-10303-21;\\n\")\n"
              "try:\n"
              "    with open(req_path, 'r', encoding='utf-8') as rf: req = json.load(rf)\n"
              "    script_path = req.get('script_path', '')\n"
              "    out_dir = req.get('output_dir', os.getcwd())\n"
              "    stem = req.get('stem', 'model_3d')\n"
              "    os.makedirs(out_dir, exist_ok=True)\n";
    if (isB123) {
        script += "    import build123d as bd\n"
                  "    ns = {'bd': bd, 'RESULT_SHAPE': None, 'result': None}\n"
                  "    with open(script_path, 'r', encoding='utf-8') as sf: exec(compile(sf.read(), script_path, 'exec'), ns)\n"
                  "    shp = ns.get('RESULT_SHAPE') or ns.get('result')\n"
                  "    if shp is None: raise RuntimeError('Script must assign RESULT_SHAPE or result')\n"
                  "    if hasattr(shp, 'part'): shp = shp.part\n"
                  "    files = {}\n"
                  "    if req.get('export_step', True):\n"
                  "        p = os.path.join(out_dir, f'{stem}.step'); bd.export_step(shp, p); files['step_path'] = p\n"
                  "    if req.get('export_stl', True):\n"
                  "        p = os.path.join(out_dir, f'{stem}.stl'); bd.export_stl(shp, p); files['stl_path'] = p\n"
                  "    verts, tris = shp.tessellate(0.25)\n"
                  "    vlist = [(float(v.X), float(v.Y), float(v.Z)) for v in verts]\n"
                  "    if req.get('export_ifc', True):\n"
                  "        p = os.path.join(out_dir, f'{stem}.ifc'); write_ifc4(stem, vlist, tris, p); files['ifc_path'] = p\n"
                  "    bb = shp.bounding_box()\n"
                  "    res = {'ok': True, 'solids_count': len(shp.solids()), 'faces_count': len(shp.faces()), 'parts_count': max(1, len(shp.solids())),\n"
                  "           'bbox_mm': [round(bb.size.X, 3), round(bb.size.Y, 3), round(bb.size.Z, 3)],\n"
                  "           'volume_mm3': round(float(shp.volume), 3), 'surface_area_mm2': round(float(shp.area), 3), 'parts': [stem]}\n"
                  "    res.update(files); write_res(res)\n";
    } else {
        script += "    import cadquery as cq\n"
                  "    ns = {'cq': cq, 'RESULT_SHAPE': None, 'result': None}\n"
                  "    with open(script_path, 'r', encoding='utf-8') as sf: exec(compile(sf.read(), script_path, 'exec'), ns)\n"
                  "    shp = ns.get('RESULT_SHAPE') or ns.get('result')\n"
                  "    if shp is None: raise RuntimeError('Script must assign RESULT_SHAPE or result')\n"
                  "    solid = shp.val() if hasattr(shp, 'val') else shp\n"
                  "    files = {}\n"
                  "    if req.get('export_step', True):\n"
                  "        p = os.path.join(out_dir, f'{stem}.step'); cq.exporters.export(shp, p); files['step_path'] = p\n"
                  "    if req.get('export_stl', True):\n"
                  "        p = os.path.join(out_dir, f'{stem}.stl'); cq.exporters.export(shp, p); files['stl_path'] = p\n"
                  "    verts, tris = solid.tessellate(0.25)\n"
                  "    vlist = [(float(v.x), float(v.y), float(v.z)) for v in verts]\n"
                  "    if req.get('export_ifc', True):\n"
                  "        p = os.path.join(out_dir, f'{stem}.ifc'); write_ifc4(stem, vlist, tris, p); files['ifc_path'] = p\n"
                  "    bb = solid.BoundingBox()\n"
                  "    res = {'ok': True, 'solids_count': len(solid.Solids()) if hasattr(solid, 'Solids') else 1,\n"
                  "           'faces_count': len(solid.Faces()) if hasattr(solid, 'Faces') else 0, 'parts_count': 1,\n"
                  "           'bbox_mm': [round(bb.xlen, 3), round(bb.ylen, 3), round(bb.zlen, 3)],\n"
                  "           'volume_mm3': round(float(solid.Volume()), 3), 'surface_area_mm2': round(float(solid.Area()), 3), 'parts': [stem]}\n"
                  "    res.update(files); write_res(res)\n";
    }
    script += "except Exception as exc:\n"
              "    write_res({'ok': False, 'error': str(exc)}); sys.exit(1)\n";
    return script;
}

QString resolveMech3dExecutableCandidate(const QString &rawCandidate)
{
    const QString trimmed = rawCandidate.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    const QFileInfo fi(trimmed);
    if (fi.exists() && fi.isFile()) {
        return fi.absoluteFilePath();
    }
    if (!trimmed.contains(QLatin1Char('/')) && !trimmed.contains(QLatin1Char('\\'))) {
        const QString found = QStandardPaths::findExecutable(trimmed);
        if (!found.isEmpty()) {
            return QFileInfo(found).absoluteFilePath();
        }
    }
    return {};
}

bool sniffMech3dHeader(const QString &filePath,
                        const QString &extLower,
                        bool &isIfcStepOut,
                        QString &headerFormatOut)
{
    isIfcStepOut = false;
    headerFormatOut = (extLower == QLatin1String("iges") || extLower == QLatin1String("igs"))
        ? QStringLiteral("iges")
        : QStringLiteral("step_generic");

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray headBytes = f.read(4096);
    const QString upper = QString::fromLatin1(headBytes).toUpper();

    if (extLower == QLatin1String("step") || extLower == QLatin1String("stp")) {
        if (upper.contains(QLatin1String("FILE_SCHEMA")) && upper.contains(QLatin1String("IFC"))) {
            isIfcStepOut = true;
            return true;
        }
        if (upper.contains(QLatin1String("AP242"))) {
            headerFormatOut = QStringLiteral("step_ap242");
        } else if (upper.contains(QLatin1String("AUTOMOTIVE_DESIGN")) || upper.contains(QLatin1String("AP214"))) {
            headerFormatOut = QStringLiteral("step_ap214");
        } else if (upper.contains(QLatin1String("CONFIG_CONTROL_DESIGN")) || upper.contains(QLatin1String("AP203"))) {
            headerFormatOut = QStringLiteral("step_ap203");
        } else {
            headerFormatOut = QStringLiteral("step_generic");
        }
        return true;
    }

    if (extLower == QLatin1String("iges") || extLower == QLatin1String("igs")) {
        if (upper.contains(QLatin1String("5.3"))) {
            headerFormatOut = QStringLiteral("iges_5_3");
        } else {
            headerFormatOut = QStringLiteral("iges");
        }
        return true;
    }

    return true;
}

QByteArray freecadMech3dBridgePython()
{
    return QByteArray(
        "import json, os, sys\n"
        "req_path = os.environ.get('AICORE_MECH3D_REQUEST', '')\n"
        "res_path = os.environ.get('AICORE_MECH3D_RESULT', '')\n"
        "def write_res(obj):\n"
        "    if res_path:\n"
        "        with open(res_path, 'w', encoding='utf-8') as f:\n"
        "            json.dump(obj, f, ensure_ascii=False)\n"
        "    else:\n"
        "        print(json.dumps(obj, ensure_ascii=False))\n"
        "try:\n"
        "    with open(req_path, 'r', encoding='utf-8') as rf:\n"
        "        req = json.load(rf)\n"
        "    inp = req.get('input_path', '')\n"
        "    out = req.get('output_path', '')\n"
        "    mode = req.get('mode', 'inspect')\n"
        "    import FreeCAD\n"
        "    import Part\n"
        "    shape = Part.read(inp)\n"
        "    bb = shape.BoundBox\n"
        "    solids = list(getattr(shape, 'Solids', []))\n"
        "    faces = list(getattr(shape, 'Faces', []))\n"
        "    doc = FreeCAD.newDocument('MechInspect')\n"
        "    feat = doc.addObject('Part::Feature', 'ImportedModel')\n"
        "    feat.Shape = shape\n"
        "    if mode == 'convert_to_stl' and out:\n"
        "        import Mesh\n"
        "        Mesh.export([feat], out)\n"
        "    elif mode == 'convert_to_obj' and out:\n"
        "        import Mesh\n"
        "        Mesh.export([feat], out)\n"
        "    elif mode == 'convert_to_ifc' and out:\n"
        "        import importIFC\n"
        "        importIFC.export([feat], out)\n"
        "    elif mode == 'convert_to_dxf' and out:\n"
        "        import importDXF\n"
        "        importDXF.export([feat], out)\n"
        "    write_res({\n"
        "        'ok': True,\n"
        "        'schema': req.get('detected_header_format', 'step_generic').upper(),\n"
        "        'solids_count': len(solids),\n"
        "        'faces_count': len(faces),\n"
        "        'parts_count': max(1, len(solids)),\n"
        "        'bbox_mm': [round(bb.XLength, 3), round(bb.YLength, 3), round(bb.ZLength, 3)],\n"
        "        'volume_mm3': round(float(getattr(shape, 'Volume', 0.0)), 3),\n"
        "        'surface_area_mm2': round(float(getattr(shape, 'Area', 0.0)), 3),\n"
        "        'parts': ['ImportedModel']\n"
        "    })\n"
        "except Exception as exc:\n"
        "    write_res({'ok': False, 'error': str(exc)})\n"
        "    sys.exit(1)\n"
    );
}

#ifdef Q_OS_WIN
void killMech3dProcessTreeRecursive(DWORD parentPid, DWORD selfPid, int depth = 0)
{
    if (parentPid == 0 || parentPid == selfPid || depth > 16) {
        return;
    }
    QList<DWORD> children;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ParentProcessID == parentPid &&
                    pe.th32ProcessID != parentPid &&
                    pe.th32ProcessID != 0 &&
                    pe.th32ProcessID != selfPid) {
                    children.append(pe.th32ProcessID);
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    for (DWORD childPid : children) {
        killMech3dProcessTreeRecursive(childPid, selfPid, depth + 1);
    }
    HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, parentPid);
    if (hProc) {
        TerminateProcess(hProc, 1);
        WaitForSingleObject(hProc, 500);
        CloseHandle(hProc);
    }
}

void terminateAndWaitMech3dJob(HANDLE hJob, qint64 rootPid)
{
    const DWORD selfPid = GetCurrentProcessId();
    QList<HANDLE> waitHandles;
    if (hJob) {
        alignas(JOBOBJECT_BASIC_PROCESS_ID_LIST) BYTE buf[4096]{};
        auto *pidList = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST *>(buf);
        DWORD retLen = 0;
        if (QueryInformationJobObject(hJob, JobObjectBasicProcessIdList, buf, sizeof(buf), &retLen)) {
            for (DWORD i = 0; i < pidList->NumberOfProcessIdsInList; ++i) {
                const DWORD pid = static_cast<DWORD>(pidList->ProcessIdList[i]);
                if (pid != 0 && pid != selfPid) {
                    HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
                    if (hp) {
                        waitHandles.append(hp);
                    }
                }
            }
        }
    }
    if (rootPid > 0) {
        killMech3dProcessTreeRecursive(static_cast<DWORD>(rootPid), selfPid);
    }
    if (hJob) {
        TerminateJobObject(hJob, 1);
    }
    for (HANDLE hp : waitHandles) {
        TerminateProcess(hp, 1);
        WaitForSingleObject(hp, 500);
        CloseHandle(hp);
    }
}
#endif

} // namespace

QJsonObject AiMechanical3dAdapterInfo::toJson() const
{
    return QJsonObject{
        {QStringLiteral("available"), available},
        {QStringLiteral("backend_kind"), backendKind},
        {QStringLiteral("executable_path"), executablePath},
        {QStringLiteral("source"), source},
        {QStringLiteral("searched_locations"), QJsonArray::fromStringList(searchedLocations)},
        {QStringLiteral("diagnostic"), diagnostic}
    };
}

AiMechanical3dAdapterInfo AiCadOfficeEngine::detectMechanical3dCliAdapter(const QString &overridePath,
                                                                          bool skipSystemDiscovery)
{
    AiMechanical3dAdapterInfo info;
    const QString ov = overridePath.trimmed();
    auto isDisabledToken = [](const QString &s) -> bool {
        return s.compare(QLatin1String("__none__"), Qt::CaseInsensitive) == 0 ||
               s.compare(QLatin1String("disabled"), Qt::CaseInsensitive) == 0;
    };

    if (!ov.isEmpty()) {
        info.source = QStringLiteral("override");
        info.searchedLocations.append(QStringLiteral("override:%1").arg(ov));
        if (isDisabledToken(ov)) {
            info.diagnostic = QStringLiteral("Внешний CLI-адаптер FreeCAD/OpenCASCADE отключён параметром override ('%1').").arg(ov);
            return info;
        }
        const QString resolved = resolveMech3dExecutableCandidate(ov);
        if (!resolved.isEmpty()) {
            info.available = true;
            info.executablePath = resolved;
            info.backendKind = classifyMech3dBackendKind(resolved);
            info.diagnostic = QStringLiteral("Обнаружен внешний STEP/IGES CLI-адаптер (override): %1").arg(QDir::toNativeSeparators(resolved));
            return info;
        }
        info.diagnostic = QStringLiteral("Указанный CLI-адаптер FreeCAD/OpenCASCADE не найден по пути: %1").arg(QDir::toNativeSeparators(ov));
        return info;
    }

    for (const char *envVar : {"AICORE_MECH3D_CLI", "AICORE_FREECAD_CMD"}) {
        const QString envVal = qEnvironmentVariable(envVar).trimmed();
        if (envVal.isEmpty()) continue;
        info.source = QStringLiteral("env");
        info.searchedLocations.append(QStringLiteral("%1=%2").arg(QString::fromLatin1(envVar), envVal));
        if (isDisabledToken(envVal)) {
            info.diagnostic = QStringLiteral("Внешний CLI-адаптер отключён переменной %1='%2'.").arg(QString::fromLatin1(envVar), envVal);
            return info;
        }
        const QString resolved = resolveMech3dExecutableCandidate(envVal);
        if (!resolved.isEmpty()) {
            info.available = true;
            info.executablePath = resolved;
            info.backendKind = classifyMech3dBackendKind(resolved);
            info.diagnostic = QStringLiteral("Обнаружен внешний STEP/IGES CLI-адаптер (%1): %2")
                                  .arg(QString::fromLatin1(envVar), QDir::toNativeSeparators(resolved));
            return info;
        }
        info.diagnostic = QStringLiteral("CLI-адаптер из %1 не найден: %2")
                              .arg(QString::fromLatin1(envVar), QDir::toNativeSeparators(envVal));
        return info;
    }

    if (!skipSystemDiscovery) {
#ifdef Q_OS_WIN
        const QStringList pathNames = {
            QStringLiteral("FreeCADCmd.exe"),
            QStringLiteral("freecadcmd.exe"),
            QStringLiteral("occt_cli.exe"),
            QStringLiteral("DRAWEXE.exe")
        };
#else
        const QStringList pathNames = {
            QStringLiteral("freecadcmd"),
            QStringLiteral("FreeCADCmd"),
            QStringLiteral("occt_cli"),
            QStringLiteral("DRAWEXE")
        };
#endif
        for (const QString &name : pathNames) {
            info.searchedLocations.append(QStringLiteral("PATH:%1").arg(name));
            const QString found = QStandardPaths::findExecutable(name);
            if (!found.isEmpty()) {
                info.available = true;
                info.source = QStringLiteral("path");
                info.executablePath = QFileInfo(found).absoluteFilePath();
                info.backendKind = classifyMech3dBackendKind(info.executablePath);
                info.diagnostic = QStringLiteral("Обнаружен системный STEP/IGES CLI-адаптер (PATH): %1")
                                      .arg(QDir::toNativeSeparators(info.executablePath));
                return info;
            }
        }

#ifdef Q_OS_WIN
        for (const QString &pfRoot : {qEnvironmentVariable("ProgramFiles", QStringLiteral("C:/Program Files")),
                                      qEnvironmentVariable("ProgramFiles(x86)", QStringLiteral("C:/Program Files (x86)"))}) {
            if (pfRoot.isEmpty() || !QDir(pfRoot).exists()) continue;
            const QStringList fcDirs = QDir(pfRoot).entryList({QStringLiteral("FreeCAD*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
            for (const QString &fcDir : fcDirs) {
                const QString cand = QDir(pfRoot).filePath(fcDir + QStringLiteral("/bin/FreeCADCmd.exe"));
                info.searchedLocations.append(QDir::toNativeSeparators(cand));
                if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
                    info.available = true;
                    info.source = QStringLiteral("standard_install");
                    info.executablePath = QFileInfo(cand).absoluteFilePath();
                    info.backendKind = QStringLiteral("freecad_cli");
                    info.diagnostic = QStringLiteral("Обнаружен FreeCADCmd: %1").arg(QDir::toNativeSeparators(info.executablePath));
                    return info;
                }
            }
        }
#endif
        const QString pyEnv = qEnvironmentVariable("AICORE_CAD3D_PYTHON").trimmed();
        if (!pyEnv.isEmpty()) {
            info.source = QStringLiteral("env");
            info.searchedLocations.append(QStringLiteral("AICORE_CAD3D_PYTHON=%1").arg(pyEnv));
            const QString resolvedPy = resolveMech3dExecutableCandidate(pyEnv);
            if (!resolvedPy.isEmpty()) {
                const QString kind = probePythonBrepModule(resolvedPy);
                if (!kind.isEmpty()) {
                    info.available = true;
                    info.executablePath = resolvedPy;
                    info.backendKind = kind;
                    info.diagnostic = QStringLiteral("Обнаружен Python B-Rep адаптер (%1): %2")
                                          .arg(kind, QDir::toNativeSeparators(resolvedPy));
                    return info;
                }
            }
        }

        // Cached one-time system probe for Python build123d / cadquery modules
        static QMutex sPyProbeMutex;
        static bool sPyProbeDone = false;
        static QString sPyProbeExe;
        static QString sPyProbeKind;
        {
            QMutexLocker lk(&sPyProbeMutex);
            if (!sPyProbeDone) {
                sPyProbeDone = true;
                for (const QString &pyName : {QStringLiteral("python"), QStringLiteral("python3"), QStringLiteral("py")}) {
                    const QString pyPath = QStandardPaths::findExecutable(pyName);
                    if (pyPath.isEmpty()) continue;
                    const QString foundKind = probePythonBrepModule(pyPath, 2500);
                    if (!foundKind.isEmpty()) {
                        sPyProbeExe = QFileInfo(pyPath).absoluteFilePath();
                        sPyProbeKind = foundKind;
                        break;
                    }
                }
            }
            if (!sPyProbeExe.isEmpty() && !sPyProbeKind.isEmpty()) {
                info.available = true;
                info.source = QStringLiteral("python_module");
                info.executablePath = sPyProbeExe;
                info.backendKind = sPyProbeKind;
                info.diagnostic = QStringLiteral("Обнаружен Python B-Rep модуль (%1): %2")
                                      .arg(sPyProbeKind, QDir::toNativeSeparators(sPyProbeExe));
                return info;
            }
        }
    }

    info.available = false;
    info.backendKind = QStringLiteral("none");
    info.source = QStringLiteral("none");
    info.diagnostic = QStringLiteral(
        "Опциональный внешний headless CLI-адаптер FreeCAD / OpenCASCADE (FreeCADCmd, occt_cli, DRAWEXE) не найден в системе. "
        "Тяжёлые C++-зависимости OpenCASCADE не вшиты в AiCore: установите FreeCADCmd в PATH или укажите путь в AICORE_MECH3D_CLI / AICORE_FREECAD_CMD.");
    return info;
}

#include "engineering/AiStepExchange.h"

QJsonObject AiCadOfficeEngine::inspectOrConvertStepIges(const QJsonObject &args)
{
    QString mode = args.value(QStringLiteral("mode")).toString(QStringLiteral("inspect")).trimmed().toLower();
    if (mode.isEmpty()) mode = QStringLiteral("inspect");

    static const QSet<QString> kSupportedModes = {
        QStringLiteral("capabilities"),
        QStringLiteral("inspect"),
        QStringLiteral("convert_to_ifc"),
        QStringLiteral("convert_to_stl"),
        QStringLiteral("convert_to_obj"),
        QStringLiteral("convert_to_dxf"),
        QStringLiteral("convert_to_dwg"),
        QStringLiteral("render_preview")
    };
    if (!kSupportedModes.contains(mode)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("unsupported_mode")},
            {QStringLiteral("error"), QStringLiteral("Неподдерживаемый режим inspect_step_iges: '%1'.").arg(mode)}
        };
    }

    const QString overrideCli = args.value(QStringLiteral("adapter_cli_path")).toString().trimmed();
    const bool skipDiscovery = args.value(QStringLiteral("skip_system_discovery")).toBool(false);
    const AiMechanical3dAdapterInfo adapter = detectMechanical3dCliAdapter(overrideCli, skipDiscovery);

    if (mode == QLatin1String("capabilities")) {
        QJsonObject caps = adapter.toJson();
        caps.insert(QStringLiteral("native_step_engine"), true);
        caps.insert(QStringLiteral("native_step_modes"), QJsonArray{
            QStringLiteral("inspect"), QStringLiteral("convert_to_stl"), QStringLiteral("convert_to_obj"),
            QStringLiteral("convert_to_ifc"), QStringLiteral("convert_to_dwg"), QStringLiteral("convert_to_dxf"),
            QStringLiteral("render_preview")
        });
        return makeOk(caps);
    }

    if (AiToolCancellation::isCancelled()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("cancelled")},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Операция STEP/IGES остановлена пользователем.")}
        };
    }

    const QString rawPath = args.value(QStringLiteral("file_path")).toString().trimmed();
    const QFileInfo fi(rawPath);
    if (rawPath.isEmpty() || !fi.exists() || !fi.isFile()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("missing_source")},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Файл STEP/IGES не найден: %1").arg(rawPath)}
        };
    }

    const QString absInputPath = fi.absoluteFilePath();
    const QString extLow = fi.suffix().toLower();
    if (extLow == QLatin1String("ifc")) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("use_native_ifc_engine")},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Файлы OpenBIM .ifc обрабатываются встроенным C++-движком (audit_ifc_model, slice_ifc_to_dwg, render_ifc_views) без внешнего FreeCAD/OpenCASCADE.")}
        };
    }
    if (extLow != QLatin1String("step") && extLow != QLatin1String("stp") &&
        extLow != QLatin1String("iges") && extLow != QLatin1String("igs")) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("unsupported_format")},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Ожидается файл STEP (.step/.stp) или IGES (.iges/.igs); получено '.%1'.").arg(extLow)}
        };
    }

    bool isIfcStep = false;
    QString headerFormat;
    sniffMech3dHeader(absInputPath, extLow, isIfcStep, headerFormat);
    if (isIfcStep) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("use_native_ifc_engine")},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Файл содержит схему FILE_SCHEMA(('IFC...')) — используйте встроенные OpenBIM-инструменты вместо STEP/IGES адаптера.")}
        };
    }

    if (!adapter.available) {
        const bool explicitBrokenCli = !overrideCli.isEmpty() &&
                                       overrideCli.compare(QLatin1String("__none__"), Qt::CaseInsensitive) != 0 &&
                                       overrideCli.compare(QLatin1String("native"), Qt::CaseInsensitive) != 0;
        const bool canUseNativeStep = !explicitBrokenCli &&
                                      (extLow == QLatin1String("step") || extLow == QLatin1String("stp")) &&
                                      (mode == QLatin1String("inspect") ||
                                       mode == QLatin1String("convert_to_stl") ||
                                       mode == QLatin1String("convert_to_obj") ||
                                       mode == QLatin1String("convert_to_ifc") ||
                                       mode == QLatin1String("convert_to_dwg") ||
                                       mode == QLatin1String("convert_to_dxf") ||
                                       mode == QLatin1String("render_preview"));
        if (canUseNativeStep) {
            QElapsedTimer natTimer;
            natTimer.start();
            QString natErr;
            AiParametric3dModel stepModel;
            AiStepInspectSummary stepSummary;
            if (!AiStepExchange::importStep(absInputPath, stepModel, &stepSummary, &natErr)) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error_code"), QStringLiteral("native_step_parse_failed")},
                    {QStringLiteral("detected_header_format"), headerFormat},
                    {QStringLiteral("error"), natErr}
                };
            }

            const QJsonObject natObj = AiStepExchange::summaryJson(stepModel, stepSummary);

            QString natOutPath;
            if (mode != QLatin1String("inspect")) {
                natOutPath = args.value(QStringLiteral("output_path")).toString().trimmed();
                if (natOutPath.isEmpty()) {
                    QString outExt = QStringLiteral("stl");
                    if (mode == QLatin1String("convert_to_ifc")) outExt = QStringLiteral("ifc");
                    else if (mode == QLatin1String("convert_to_obj")) outExt = QStringLiteral("obj");
                    else if (mode == QLatin1String("convert_to_dwg")) outExt = QStringLiteral("dwg");
                    else if (mode == QLatin1String("convert_to_dxf")) outExt = QStringLiteral("dxf");
                    else if (mode == QLatin1String("render_preview")) outExt = QStringLiteral("png");
                    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
                    natOutPath = defaultTempDir() + QStringLiteral("step_native_%1.%2").arg(uid, outExt);
                }
                const QFileInfo outFi(natOutPath);
                QDir().mkpath(outFi.absolutePath());
                natOutPath = outFi.absoluteFilePath();

                if (stepModel.parts.isEmpty()) {
                    return QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error_code"), QStringLiteral("native_step_no_mesh")},
                        {QStringLiteral("error"), QStringLiteral("В файле STEP нет геометрии, которую можно преобразовать. ") + stepSummary.warnings.join(QLatin1Char(' '))}
                    };
                }

                bool convOk = false;
                if (mode == QLatin1String("convert_to_stl")) {
                    convOk = AiParametric3dEngine::exportAsciiStl(stepModel, natOutPath, &natErr);
                } else if (mode == QLatin1String("convert_to_obj")) {
                    convOk = AiParametric3dEngine::exportObj(stepModel, natOutPath, &natErr);
                } else if (mode == QLatin1String("convert_to_ifc")) {
                    convOk = AiParametric3dEngine::exportIfc4(stepModel, natOutPath, &natErr);
                } else if (mode == QLatin1String("convert_to_dwg") || mode == QLatin1String("convert_to_dxf")) {
                    const QString tmpIfc = QDir(outFi.absolutePath()).filePath(outFi.completeBaseName() + QStringLiteral("_tmp.ifc"));
                    if (AiParametric3dEngine::exportIfc4(stepModel, tmpIfc, &natErr)) {
                        AiIfcSliceOptions slOpts;
                        slOpts.views = {QStringLiteral("front"), QStringLiteral("top"), QStringLiteral("right")};
                        slOpts.layoutMode = QStringLiteral("single_sheet");
                        slOpts.standardsProfile = args.value(QStringLiteral("standards_profile")).toString(QStringLiteral("RU_GOST"));
                        slOpts.projectName = stepModel.modelName;
                        // An assumed material or an incomplete model must not end up in the title block.
                        const bool massKnown = stepSummary.complete && std::all_of(stepModel.parts.cbegin(), stepModel.parts.cend(), [](const AiParametric3dPartMesh &p) {
                            return p.isClosed && (p.materialSpec.resolvedFromCatalog || p.materialSpec.isCustom);
                        });
                        const bool isRu = slOpts.standardsProfile.startsWith(QLatin1String("RU_"), Qt::CaseInsensitive);
                        if (stepModel.totalMassKg > 0.0 && isRu) slOpts.titleBlockForm = 1;
                        if (stepModel.totalMassKg > 0.0 && massKnown) {
                            slOpts.titleBlockMassText = AiMaterialCatalog::formatMassForTitleBlock(stepModel.totalMassKg, isRu);
                            slOpts.titleBlockMaterial = stepModel.primaryMaterialLabel;
                        }
                        AiIfcSliceResult slRes;
                        convOk = AiIfc2dSlicer::sliceIfcToDwg(tmpIfc, natOutPath, slOpts, slRes, false) && slRes.ok;
                        if (!convOk) natErr = slRes.error;
                        QFile::remove(tmpIfc);
                    }
                } else if (mode == QLatin1String("render_preview")) {
                    const QString tmpIfc = QDir(outFi.absolutePath()).filePath(outFi.completeBaseName() + QStringLiteral("_tmp.ifc"));
                    if (AiParametric3dEngine::exportIfc4(stepModel, tmpIfc, &natErr)) {
                        AiIfc3dRenderOptions rOpts;
                        const QJsonObject rRes = AiIfc3dScene::renderMultiViewPngs(tmpIfc, outFi.absolutePath(), {QStringLiteral("iso_sw")}, 1024, 768, rOpts);
                        if (rRes.value(QStringLiteral("ok")).toBool()) {
                            const QJsonObject rp = rRes.contains(QStringLiteral("result")) ? rRes.value(QStringLiteral("result")).toObject() : rRes;
                            const QJsonArray vs = rp.value(QStringLiteral("views")).toArray();
                            if (!vs.isEmpty()) {
                                const QString produced = vs.first().toObject().value(QStringLiteral("png_path")).toString();
                                if (!produced.isEmpty() && QFileInfo::exists(produced)) {
                                    if (produced != natOutPath) {
                                        QFile::remove(natOutPath);
                                        QFile::copy(produced, natOutPath);
                                    }
                                    convOk = true;
                                }
                            }
                        } else {
                            natErr = rRes.value(QStringLiteral("error")).toString();
                        }
                        QFile::remove(tmpIfc);
                    }
                }
                if (!convOk) {
                    return QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error_code"), QStringLiteral("native_step_convert_failed")},
                        {QStringLiteral("error"), natErr}
                    };
                }
            }

            QJsonObject resOut{
                {QStringLiteral("mode"), mode},
                {QStringLiteral("file_path"), absInputPath},
                {QStringLiteral("detected_header_format"), headerFormat},
                {QStringLiteral("native_step_engine"), true},
                {QStringLiteral("elapsed_ms"), natTimer.elapsed()},
                {QStringLiteral("adapter"), adapter.toJson()},
                {QStringLiteral("model"), natObj}
            };
            if (!natOutPath.isEmpty()) resOut.insert(QStringLiteral("output_path"), natOutPath);
            for (const QString &k : {QStringLiteral("schema"),
                                     QStringLiteral("complete"),
                                     QStringLiteral("warnings"),
                                     QStringLiteral("volume_known"),
                                     QStringLiteral("skipped_faces_count"),
                                     QStringLiteral("faceting_tolerance_mm"),
                                     QStringLiteral("volume_tolerance_mm3"),
                                     QStringLiteral("volume_tolerance_percent"),
                                     QStringLiteral("unit"),
                                     QStringLiteral("solids_count"),
                                     QStringLiteral("shells_count"),
                                     QStringLiteral("parts_count"),
                                     QStringLiteral("faces_count"),
                                     QStringLiteral("assembly_relations_count"),
                                     QStringLiteral("bbox_mm"),
                                     QStringLiteral("volume_mm3"),
                                     QStringLiteral("surface_area_mm2"),
                                     QStringLiteral("mass_properties"),
                                     QStringLiteral("parts")}) {
                if (natObj.contains(k)) resOut.insert(k, natObj.value(k));
            }
            return makeOk(resOut);
        }

        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("adapter_unavailable")},
            {QStringLiteral("adapter_available"), false},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("detected_header_format"), headerFormat},
            {QStringLiteral("error"), adapter.diagnostic}
        };
    }

    QString outputPath;
    if (mode != QLatin1String("inspect")) {
        outputPath = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (outputPath.isEmpty()) {
            QString outExt = QStringLiteral("stl");
            if (mode == QLatin1String("convert_to_ifc")) outExt = QStringLiteral("ifc");
            else if (mode == QLatin1String("convert_to_obj")) outExt = QStringLiteral("obj");
            else if (mode == QLatin1String("convert_to_dxf")) outExt = QStringLiteral("dxf");
            else if (mode == QLatin1String("render_preview")) outExt = QStringLiteral("png");
            const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
            outputPath = defaultTempDir() + QStringLiteral("mech3d_%1.%2").arg(uid, outExt);
        }
        const QFileInfo outFi(outputPath);
        QDir().mkpath(outFi.absolutePath());
        outputPath = outFi.absoluteFilePath();
    }

    const QString workUid = QUuid::createUuid().toString(QUuid::Id128).left(10);
    const QString workDir = QDir(defaultTempDir()).filePath(QStringLiteral("mech3d_work_%1").arg(workUid));
    QDir().mkpath(workDir);
    const auto cleanupWork = qScopeGuard([workDir]() {
        QDir(workDir).removeRecursively();
    });

    const QString reqJsonPath = QDir(workDir).filePath(QStringLiteral("request.json"));
    const QString resJsonPath = QDir(workDir).filePath(QStringLiteral("result.json"));
    const QString stdProfile = args.value(QStringLiteral("standards_profile")).toString(QStringLiteral("RU_GOST")).trimmed();

    QJsonObject reqObj{
        {QStringLiteral("mode"), mode},
        {QStringLiteral("input_path"), QDir::toNativeSeparators(absInputPath)},
        {QStringLiteral("detected_header_format"), headerFormat},
        {QStringLiteral("standards_profile"), stdProfile},
        {QStringLiteral("result_json_path"), QDir::toNativeSeparators(resJsonPath)}
    };
    if (!outputPath.isEmpty()) {
        reqObj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outputPath));
    }
    {
        QFile rf(reqJsonPath);
        if (!rf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return makeError(QStringLiteral("Не удалось создать временный request.json для STEP/IGES CLI-адаптера."));
        }
        rf.write(QJsonDocument(reqObj).toJson(QJsonDocument::Compact));
        rf.close();
    }

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("AICORE_MECH3D_REQUEST"), QDir::toNativeSeparators(reqJsonPath));
    env.insert(QStringLiteral("AICORE_MECH3D_RESULT"), QDir::toNativeSeparators(resJsonPath));
    env.insert(QStringLiteral("AICORE_MECH3D_INPUT"), QDir::toNativeSeparators(absInputPath));
    env.insert(QStringLiteral("AICORE_MECH3D_MODE"), mode);
    if (!outputPath.isEmpty()) {
        env.insert(QStringLiteral("AICORE_MECH3D_OUTPUT"), QDir::toNativeSeparators(outputPath));
    } else {
        env.remove(QStringLiteral("AICORE_MECH3D_OUTPUT"));
    }
    proc.setProcessEnvironment(env);
    proc.setWorkingDirectory(workDir);

    QString program = adapter.executablePath;
    QStringList procArgs;
    if (adapter.backendKind == QLatin1String("freecad_cli")) {
        const QString pyPath = QDir(workDir).filePath(QStringLiteral("run_freecad_mech3d.py"));
        QFile pf(pyPath);
        if (!pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return makeError(QStringLiteral("Не удалось записать FreeCAD Python bridge script."));
        }
        pf.write(freecadMech3dBridgePython());
        pf.close();
        procArgs << QDir::toNativeSeparators(pyPath);
    } else {
#ifdef Q_OS_WIN
        if (adapter.executablePath.endsWith(QLatin1String(".cmd"), Qt::CaseInsensitive) ||
            adapter.executablePath.endsWith(QLatin1String(".bat"), Qt::CaseInsensitive)) {
            program = QStringLiteral("cmd.exe");
            procArgs << QStringLiteral("/d")
                     << QStringLiteral("/c")
                     << QStringLiteral("call")
                     << QDir::toNativeSeparators(adapter.executablePath)
                     << QStringLiteral("--request") << QDir::toNativeSeparators(reqJsonPath)
                     << QStringLiteral("--result") << QDir::toNativeSeparators(resJsonPath);
        } else {
            procArgs << QStringLiteral("--request") << QDir::toNativeSeparators(reqJsonPath)
                     << QStringLiteral("--result") << QDir::toNativeSeparators(resJsonPath);
        }
#else
        if (adapter.executablePath.endsWith(QLatin1String(".sh"), Qt::CaseInsensitive)) {
            program = QStringLiteral("/bin/sh");
            procArgs << adapter.executablePath
                     << QStringLiteral("--request") << reqJsonPath
                     << QStringLiteral("--result") << resJsonPath;
        } else {
            procArgs << QStringLiteral("--request") << reqJsonPath
                     << QStringLiteral("--result") << resJsonPath;
        }
#endif
    }

    QElapsedTimer timer;
    timer.start();
    proc.start(program, procArgs);
    if (!proc.waitForStarted(5000)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("adapter_start_failed")},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Не удалось запустить внешний CLI STEP/IGES (%1): %2").arg(program, proc.errorString())}
        };
    }

#ifdef Q_OS_WIN
    const qint64 rootPid = proc.processId();
    HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
    if (hJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        if (rootPid > 0) {
            HANDLE hRootProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(rootPid));
            if (hRootProc) {
                AssignProcessToJobObject(hJob, hRootProc);
                CloseHandle(hRootProc);
            }
        }
    }
    const auto cleanupJob = qScopeGuard([hJob]() {
        if (hJob) {
            terminateAndWaitMech3dJob(hJob, 0);
            CloseHandle(hJob);
        }
    });
#endif

    const int timeoutMs = qBound(250, args.value(QStringLiteral("timeout_ms")).toInt(60000), 300000);
    const AiProcWaitResult waitRes = AiToolCancellation::waitForProcess(proc, timeoutMs);
    const qint64 elapsedMs = timer.elapsed();

    if (waitRes == AiProcWaitResult::TimedOut || waitRes == AiProcWaitResult::Cancelled) {
#ifdef Q_OS_WIN
        terminateAndWaitMech3dJob(hJob, rootPid);
#endif
        if (proc.state() != QProcess::NotRunning) {
            proc.kill();
            proc.waitForFinished(2000);
        }
        proc.close();
        const bool isTimeout = (waitRes == AiProcWaitResult::TimedOut);
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), isTimeout ? QStringLiteral("timeout") : QStringLiteral("cancelled")},
            {QStringLiteral("process_terminated"), true},
            {QStringLiteral("elapsed_ms"), elapsedMs},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), isTimeout
                ? QStringLiteral("Внешний CLI-адаптер STEP/IGES превысил таймаут %1 мс и был остановлен.").arg(timeoutMs)
                : QStringLiteral("Операция STEP/IGES отменена пользователем.")}
        };
    }

    const QByteArray stdoutBytes = proc.readAllStandardOutput();
    const QByteArray stderrBytes = proc.readAllStandardError();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("adapter_failed")},
            {QStringLiteral("exit_code"), proc.exitCode()},
            {QStringLiteral("stderr_tail"), QString::fromUtf8(stderrBytes).trimmed().left(1000)},
            {QStringLiteral("elapsed_ms"), elapsedMs},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Внешний CLI-адаптер STEP/IGES завершился с кодом %1.").arg(proc.exitCode())}
        };
    }

    QByteArray resultBytes;
    if (QFileInfo::exists(resJsonPath)) {
        QFile rf(resJsonPath);
        if (rf.open(QIODevice::ReadOnly)) {
            resultBytes = rf.readAll().trimmed();
        }
    }
    if (resultBytes.isEmpty()) {
        resultBytes = stdoutBytes.trimmed();
    }

    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(resultBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("invalid_adapter_output")},
            {QStringLiteral("elapsed_ms"), elapsedMs},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Внешний CLI-адаптер вернул некорректный JSON (%1).").arg(parseErr.errorString())}
        };
    }

    const QJsonObject adapterObj = doc.object();
    if (adapterObj.contains(QStringLiteral("ok")) && !adapterObj.value(QStringLiteral("ok")).toBool(true)) {
        const QString adErr = adapterObj.value(QStringLiteral("error")).toString().trimmed();
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("adapter_reported_error")},
            {QStringLiteral("elapsed_ms"), elapsedMs},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), adErr.isEmpty() ? QStringLiteral("CLI-адаптер сообщил об ошибке обработки STEP/IGES.") : adErr}
        };
    }

    if (mode != QLatin1String("inspect")) {
        const QFileInfo outCheck(outputPath);
        if (!outCheck.exists() || outCheck.size() <= 0) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error_code"), QStringLiteral("missing_output")},
                {QStringLiteral("output_path"), outputPath},
                {QStringLiteral("elapsed_ms"), elapsedMs},
                {QStringLiteral("adapter"), adapter.toJson()},
                {QStringLiteral("error"), QStringLiteral("CLI-адаптер завершился без ошибки, но целевой файл не создан: %1").arg(outputPath)}
            };
        }
    }

    QJsonObject resOut{
        {QStringLiteral("mode"), mode},
        {QStringLiteral("file_path"), absInputPath},
        {QStringLiteral("detected_header_format"), headerFormat},
        {QStringLiteral("elapsed_ms"), elapsedMs},
        {QStringLiteral("adapter"), adapter.toJson()},
        {QStringLiteral("model"), adapterObj}
    };
    if (!outputPath.isEmpty()) {
        resOut.insert(QStringLiteral("output_path"), outputPath);
    }
    for (const QString &k : {QStringLiteral("schema"),
                             QStringLiteral("solids_count"),
                             QStringLiteral("parts_count"),
                             QStringLiteral("faces_count"),
                             QStringLiteral("bbox_mm"),
                             QStringLiteral("volume_mm3"),
                             QStringLiteral("surface_area_mm2"),
                             QStringLiteral("parts")}) {
        if (adapterObj.contains(k)) {
            resOut.insert(k, adapterObj.value(k));
        }
    }
    return makeOk(resOut);
}

QJsonObject AiCadOfficeEngine::buildCad3d(const QJsonObject &args)
{
    QString mode = args.value(QStringLiteral("mode")).toString().trimmed().toLower();
    if (mode.isEmpty()) {
        if (!args.value(QStringLiteral("script")).toString().trimmed().isEmpty()) {
            mode = QStringLiteral("execute_script");
        } else if (!args.value(QStringLiteral("parts")).toArray().isEmpty()) {
            mode = QStringLiteral("build_parametric");
        } else {
            mode = QStringLiteral("capabilities");
        }
    }

    const QString overrideCli = args.value(QStringLiteral("adapter_cli_path")).toString().trimmed();
    const bool skipDiscovery = args.value(QStringLiteral("skip_system_discovery")).toBool(false);

    if (mode == QLatin1String("capabilities")) {
        const AiMechanical3dAdapterInfo adapter = detectMechanical3dCliAdapter(overrideCli, skipDiscovery);
        return makeOk(QJsonObject{
            {QStringLiteral("native_parametric_engine"), QJsonObject{
                {QStringLiteral("available"), true},
                {QStringLiteral("engine"), QStringLiteral("AiParametric3dEngine (Pure C++20)")},
                {QStringLiteral("units"), QStringLiteral("mm")},
                {QStringLiteral("primitives"), QJsonArray{
                    QStringLiteral("box"), QStringLiteral("cylinder"), QStringLiteral("cone"),
                    QStringLiteral("frustum"), QStringLiteral("sphere"), QStringLiteral("extrude"),
                    QStringLiteral("loft"), QStringLiteral("revolve"), QStringLiteral("mesh")
                }},
                {QStringLiteral("exports"), QJsonArray{
                    QStringLiteral("step"), QStringLiteral("ifc"), QStringLiteral("stl"), QStringLiteral("obj"),
                    QStringLiteral("dwg"), QStringLiteral("png_views")
                }}
            }},
            {QStringLiteral("external_brep_adapter"), adapter.toJson()},
            {QStringLiteral("recommended_mode"), adapter.available
                ? QStringLiteral("execute_script_or_build_parametric")
                : QStringLiteral("build_parametric")}
        });
    }

    if (mode != QLatin1String("build_parametric") && mode != QLatin1String("execute_script")) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("unsupported_mode")},
            {QStringLiteral("error"), QStringLiteral("Неподдерживаемый режим build_cad_3d: '%1' (допустимы capabilities, build_parametric, execute_script).").arg(mode)}
        };
    }

    if (AiToolCancellation::isCancelled()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("cancelled")},
            {QStringLiteral("error"), QStringLiteral("Построение 3D-модели остановлено пользователем.")}
        };
    }

    QString outDir = args.value(QStringLiteral("output_dir")).toString().trimmed();
    if (outDir.isEmpty()) {
        const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
        outDir = QDir(defaultTempDir()).filePath(QStringLiteral("cad3d_%1").arg(uid));
    }
    QDir().mkpath(outDir);
    outDir = QDir::cleanPath(QFileInfo(outDir).absoluteFilePath());

    QString rawName = args.value(QStringLiteral("name")).toString(QStringLiteral("model_3d")).trimmed();
    QString stem = rawName;
    stem.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\s]+")), QStringLiteral("_"));
    if (stem.isEmpty()) stem = QStringLiteral("model_3d");

    const bool exportStl = args.value(QStringLiteral("export_stl")).toBool(true);
    const bool exportObj = args.value(QStringLiteral("export_obj")).toBool(false);
    const bool exportStep = args.value(QStringLiteral("export_step")).toBool(true);
    const bool exportDwg = args.value(QStringLiteral("export_dwg")).toBool(true);
    const QString stdProfile = args.value(QStringLiteral("standards_profile")).toString(QStringLiteral("RU_GOST")).trimmed();
    const QString layoutMode = args.value(QStringLiteral("layout_mode")).toString(QStringLiteral("single_sheet")).trimmed();
    const QString sheetFormat = args.value(QStringLiteral("sheet_format")).toString(QStringLiteral("AUTO")).trimmed();
    const double scaleDenom = AiAgentService::parseUniversalScaleDenominator(args.value(QStringLiteral("scale")), 0.0);

    QStringList dwgViews;
    if (args.contains(QStringLiteral("dwg_views"))) {
        for (const QJsonValue &vv : args.value(QStringLiteral("dwg_views")).toArray()) {
            const QString s = vv.toString().trimmed();
            if (!s.isEmpty()) dwgViews.append(s);
        }
    } else {
        dwgViews = {QStringLiteral("front"), QStringLiteral("top"), QStringLiteral("right")};
    }

    QStringList renderViews;
    if (args.contains(QStringLiteral("render_views"))) {
        for (const QJsonValue &vv : args.value(QStringLiteral("render_views")).toArray()) {
            const QString s = vv.toString().trimmed();
            if (!s.isEmpty()) renderViews.append(s);
        }
    } else {
        renderViews = {QStringLiteral("iso_sw"), QStringLiteral("front"), QStringLiteral("top"), QStringLiteral("right")};
    }

    auto attachSync2dAndRenders = [&](const QString &ifcPath,
                                      QStringList &genFiles,
                                      QJsonObject &resObj,
                                      double computedMassKg = 0.0,
                                      const QString &computedMaterial = QString()) {
        if (ifcPath.isEmpty() || !QFileInfo::exists(ifcPath)) return;

        if (exportDwg && !dwgViews.isEmpty()) {
            const QString dwgPath = QDir(outDir).filePath(stem + QStringLiteral(".dwg"));
            AiIfcSliceOptions slOpts;
            slOpts.views = dwgViews;
            slOpts.layoutMode = layoutMode.isEmpty() ? QStringLiteral("single_sheet") : layoutMode;
            slOpts.standardsProfile = stdProfile.isEmpty() ? QStringLiteral("RU_GOST") : stdProfile;
            slOpts.sheetFormat = sheetFormat.isEmpty() ? QStringLiteral("AUTO") : sheetFormat;
            slOpts.requestedScaleDenom = scaleDenom;
            slOpts.projectName = rawName;
            slOpts.projectCode = args.value(QStringLiteral("project_code")).toString().trimmed();
            const QString secAxis = args.value(QStringLiteral("section_axis")).toString().trimmed();
            if (!secAxis.isEmpty()) slOpts.sectionAxis = secAxis;
            if (args.contains(QStringLiteral("section_cut_m")) && !args.value(QStringLiteral("section_cut_m")).isNull()) {
                slOpts.hasSectionCutCoordM = true;
                slOpts.sectionCutCoordM = args.value(QStringLiteral("section_cut_m")).toDouble(0.0);
            }
            const QString secName = args.value(QStringLiteral("section_name")).toString().trimmed();
            if (!secName.isEmpty()) slOpts.sectionName = secName;
            if (computedMassKg > 0.0) {
                const bool isRuGost = slOpts.standardsProfile.startsWith(QLatin1String("RU_"), Qt::CaseInsensitive) ||
                                      slOpts.standardsProfile.contains(QLatin1String("GOST"), Qt::CaseInsensitive);
                slOpts.titleBlockMassText = AiMaterialCatalog::formatMassForTitleBlock(computedMassKg, isRuGost);
                if (isRuGost) {
                    slOpts.titleBlockForm = 1; // GOST 2.104 Form 1 (ESKD with Mass & Material cells)
                }
            }
            if (args.contains(QStringLiteral("title_block_form")) && !args.value(QStringLiteral("title_block_form")).isNull()) {
                slOpts.titleBlockForm = args.value(QStringLiteral("title_block_form")).toInt(slOpts.titleBlockForm);
            }
            if (!computedMaterial.trimmed().isEmpty()) {
                slOpts.titleBlockMaterial = computedMaterial.trimmed();
            }
            if (args.contains(QStringLiteral("include_hidden_lines")) && !args.value(QStringLiteral("include_hidden_lines")).isNull()) {
                slOpts.hasIncludeHiddenLines = true;
                slOpts.includeHiddenLines = args.value(QStringLiteral("include_hidden_lines")).toBool(true);
            }
            AiIfcSliceResult slRes;
            if (AiIfc2dSlicer::sliceIfcToDwg(ifcPath, dwgPath, slOpts, slRes, true) && slRes.ok) {
                resObj.insert(QStringLiteral("dwg_path"), QDir::toNativeSeparators(slRes.dwgPath));
                resObj.insert(QStringLiteral("dwg_result"), slRes.dwgBuildResult);
                resObj.insert(QStringLiteral("synchronized_2d_from_3d"), true);
                genFiles.append(slRes.dwgPath);
                const QString prevPng = slRes.dwgBuildResult.value(QStringLiteral("preview_png")).toString().trimmed();
                if (!prevPng.isEmpty() && QFileInfo::exists(prevPng)) {
                    resObj.insert(QStringLiteral("preview_png"), QDir::toNativeSeparators(prevPng));
                }
            } else {
                resObj.insert(QStringLiteral("synchronized_2d_from_3d"), false);
                resObj.insert(QStringLiteral("dwg_error"), slRes.error);
            }
        }

        if (!renderViews.isEmpty()) {
            const QString viewsDir = QDir(outDir).filePath(QStringLiteral("views_3d"));
            QDir().mkpath(viewsDir);
            AiIfc3dRenderOptions rOpts;
            rOpts.darkBackground = args.value(QStringLiteral("dark_background")).toBool(false);
            const QJsonObject renderRes = AiIfc3dScene::renderMultiViewPngs(ifcPath, viewsDir, renderViews, 1024, 768, rOpts);
            if (renderRes.value(QStringLiteral("ok")).toBool()) {
                const QJsonObject renderPayload = renderRes.contains(QStringLiteral("result"))
                    ? renderRes.value(QStringLiteral("result")).toObject()
                    : renderRes;
                const QJsonArray vArr = renderPayload.value(QStringLiteral("views")).toArray();
                resObj.insert(QStringLiteral("views"), vArr);
                resObj.insert(QStringLiteral("rendered_count"), renderPayload.value(QStringLiteral("rendered_count")).toInt(vArr.size()));
                for (const QJsonValue &vv : vArr) {
                    const QString png = vv.toObject().value(QStringLiteral("png_path")).toString().trimmed();
                    if (!png.isEmpty() && QFileInfo::exists(png)) {
                        genFiles.append(png);
                    }
                }
            } else {
                resObj.insert(QStringLiteral("render_error"), renderRes.value(QStringLiteral("error")).toString());
            }
        }
    };

    if (mode == QLatin1String("build_parametric")) {
        AiParametric3dModel model;
        QString err;
        if (!AiParametric3dEngine::buildFromJson(args, model, &err)) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error_code"), QStringLiteral("invalid_parametric_spec")},
                {QStringLiteral("error"), err}
            };
        }

        QStringList genFiles;
        const QString ifcPath = QDir(outDir).filePath(stem + QStringLiteral(".ifc"));
        if (!AiParametric3dEngine::exportIfc4(model, ifcPath, &err)) {
            return makeError(err);
        }
        genFiles.append(ifcPath);

        QString stlPath;
        if (exportStl) {
            stlPath = QDir(outDir).filePath(stem + QStringLiteral(".stl"));
            if (!AiParametric3dEngine::exportAsciiStl(model, stlPath, &err)) {
                return makeError(err);
            }
            genFiles.append(stlPath);
        }

        QString objPath;
        if (exportObj) {
            objPath = QDir(outDir).filePath(stem + QStringLiteral(".obj"));
            if (!AiParametric3dEngine::exportObj(model, objPath, &err)) {
                return makeError(err);
            }
            genFiles.append(objPath);
        }

        QString stepPath;
        if (exportStep) {
            stepPath = QDir(outDir).filePath(stem + QStringLiteral(".step"));
            if (!AiStepExchange::exportStepAp214(model, stepPath, &err)) {
                return makeError(err);
            }
            genFiles.append(stepPath);
        }

        QJsonObject resOut = model.toSummaryJson();
        resOut.insert(QStringLiteral("mode"), mode);
        resOut.insert(QStringLiteral("engine"), QStringLiteral("AiParametric3dEngine (Pure C++20)"));
        resOut.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(outDir));
        resOut.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(ifcPath));
        resOut.insert(QStringLiteral("ifc_path"), QDir::toNativeSeparators(ifcPath));
        if (!stepPath.isEmpty()) resOut.insert(QStringLiteral("step_path"), QDir::toNativeSeparators(stepPath));
        if (!stlPath.isEmpty()) resOut.insert(QStringLiteral("stl_path"), QDir::toNativeSeparators(stlPath));
        if (!objPath.isEmpty()) resOut.insert(QStringLiteral("obj_path"), QDir::toNativeSeparators(objPath));

        attachSync2dAndRenders(ifcPath, genFiles, resOut, model.totalMassKg, model.primaryMaterialLabel);

        QJsonArray gfArr;
        for (const QString &f : genFiles) gfArr.append(QDir::toNativeSeparators(f));
        resOut.insert(QStringLiteral("generated_files"), gfArr);
        return makeOk(resOut);
    }

    // mode == "execute_script"
    const QString userScript = args.value(QStringLiteral("script")).toString();
    if (userScript.trimmed().isEmpty()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("missing_script")},
            {QStringLiteral("error"), QStringLiteral("Для режима execute_script передайте непустой параметр 'script'.")}
        };
    }

    const AiMechanical3dAdapterInfo adapter = detectMechanical3dCliAdapter(overrideCli, skipDiscovery);
    if (!adapter.available) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("adapter_unavailable")},
            {QStringLiteral("adapter_available"), false},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("hint"), QStringLiteral("Встроенный режим mode='build_parametric' работает без внешних CAD-ядер. Для B-Rep скриптов установите FreeCADCmd или Python-пакеты cadquery / build123d.")},
            {QStringLiteral("error"), adapter.diagnostic}
        };
    }

    const QString workUid = QUuid::createUuid().toString(QUuid::Id128).left(10);
    const QString workDir = QDir(defaultTempDir()).filePath(QStringLiteral("cad3d_work_%1").arg(workUid));
    QDir().mkpath(workDir);
    const auto cleanupWork = qScopeGuard([workDir]() {
        QDir(workDir).removeRecursively();
    });

    const QString scriptPath = QDir(workDir).filePath(QStringLiteral("user_script.py"));
    {
        QFile sf(scriptPath);
        if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return makeError(QStringLiteral("Не удалось записать user_script.py во временный каталог."));
        }
        sf.write(userScript.toUtf8());
        sf.close();
    }

    const QString reqJsonPath = QDir(workDir).filePath(QStringLiteral("request.json"));
    const QString resJsonPath = QDir(workDir).filePath(QStringLiteral("result.json"));
    const QJsonObject reqObj{
        {QStringLiteral("mode"), QStringLiteral("execute_script")},
        {QStringLiteral("stem"), stem},
        {QStringLiteral("script_path"), QDir::toNativeSeparators(scriptPath)},
        {QStringLiteral("output_dir"), QDir::toNativeSeparators(outDir)},
        {QStringLiteral("export_step"), exportStep},
        {QStringLiteral("export_stl"), exportStl},
        {QStringLiteral("export_obj"), exportObj},
        {QStringLiteral("export_ifc"), true},
        {QStringLiteral("standards_profile"), stdProfile},
        {QStringLiteral("result_json_path"), QDir::toNativeSeparators(resJsonPath)}
    };
    {
        QFile rf(reqJsonPath);
        if (!rf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return makeError(QStringLiteral("Не удалось создать request.json для 3D-скрипта."));
        }
        rf.write(QJsonDocument(reqObj).toJson(QJsonDocument::Compact));
        rf.close();
    }

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("AICORE_MECH3D_REQUEST"), QDir::toNativeSeparators(reqJsonPath));
    env.insert(QStringLiteral("AICORE_MECH3D_RESULT"), QDir::toNativeSeparators(resJsonPath));
    env.insert(QStringLiteral("AICORE_MECH3D_MODE"), QStringLiteral("execute_script"));
    env.insert(QStringLiteral("AICORE_MECH3D_SCRIPT"), QDir::toNativeSeparators(scriptPath));
    env.insert(QStringLiteral("AICORE_MECH3D_OUTPUT_DIR"), QDir::toNativeSeparators(outDir));
    proc.setProcessEnvironment(env);
    proc.setWorkingDirectory(workDir);

    QString program = adapter.executablePath;
    QStringList procArgs;
    if (adapter.backendKind == QLatin1String("freecad_cli")) {
        const QString pyPath = QDir(workDir).filePath(QStringLiteral("run_freecad_script.py"));
        QFile pf(pyPath);
        if (!pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return makeError(QStringLiteral("Не удалось записать FreeCAD script bridge."));
        }
        pf.write(freecadScriptBridgePython());
        pf.close();
        procArgs << QDir::toNativeSeparators(pyPath);
    } else if (adapter.backendKind == QLatin1String("cadquery_python") ||
               adapter.backendKind == QLatin1String("build123d_python")) {
        const QString pyPath = QDir(workDir).filePath(QStringLiteral("run_py_brep.py"));
        QFile pf(pyPath);
        if (!pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return makeError(QStringLiteral("Не удалось записать Python B-Rep bridge."));
        }
        pf.write(pythonBrepScriptBridge(adapter.backendKind));
        pf.close();
        procArgs << QDir::toNativeSeparators(pyPath);
    } else {
#ifdef Q_OS_WIN
        if (adapter.executablePath.endsWith(QLatin1String(".cmd"), Qt::CaseInsensitive) ||
            adapter.executablePath.endsWith(QLatin1String(".bat"), Qt::CaseInsensitive)) {
            program = QStringLiteral("cmd.exe");
            procArgs << QStringLiteral("/d") << QStringLiteral("/c") << QStringLiteral("call")
                     << QDir::toNativeSeparators(adapter.executablePath)
                     << QStringLiteral("--request") << QDir::toNativeSeparators(reqJsonPath)
                     << QStringLiteral("--result") << QDir::toNativeSeparators(resJsonPath);
        } else {
            procArgs << QStringLiteral("--request") << QDir::toNativeSeparators(reqJsonPath)
                     << QStringLiteral("--result") << QDir::toNativeSeparators(resJsonPath);
        }
#else
        if (adapter.executablePath.endsWith(QLatin1String(".sh"), Qt::CaseInsensitive)) {
            program = QStringLiteral("/bin/sh");
            procArgs << adapter.executablePath
                     << QStringLiteral("--request") << reqJsonPath
                     << QStringLiteral("--result") << resJsonPath;
        } else {
            procArgs << QStringLiteral("--request") << reqJsonPath
                     << QStringLiteral("--result") << resJsonPath;
        }
#endif
    }

    QElapsedTimer timer;
    timer.start();
    proc.start(program, procArgs);
    if (!proc.waitForStarted(5000)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("adapter_start_failed")},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("Не удалось запустить B-Rep адаптер (%1): %2").arg(program, proc.errorString())}
        };
    }

#ifdef Q_OS_WIN
    const qint64 rootPid = proc.processId();
    HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
    if (hJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        if (rootPid > 0) {
            HANDLE hRootProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(rootPid));
            if (hRootProc) {
                AssignProcessToJobObject(hJob, hRootProc);
                CloseHandle(hRootProc);
            }
        }
    }
    const auto cleanupJob = qScopeGuard([hJob]() {
        if (hJob) {
            terminateAndWaitMech3dJob(hJob, 0);
            CloseHandle(hJob);
        }
    });
#endif

    const int timeoutMs = qBound(250, args.value(QStringLiteral("timeout_ms")).toInt(60000), 300000);
    const AiProcWaitResult waitRes = AiToolCancellation::waitForProcess(proc, timeoutMs);
    const qint64 elapsedMs = timer.elapsed();

    if (waitRes == AiProcWaitResult::TimedOut || waitRes == AiProcWaitResult::Cancelled) {
#ifdef Q_OS_WIN
        terminateAndWaitMech3dJob(hJob, rootPid);
#endif
        if (proc.state() != QProcess::NotRunning) {
            proc.kill();
            proc.waitForFinished(2000);
        }
        proc.close();
        const bool isTimeout = (waitRes == AiProcWaitResult::TimedOut);
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), isTimeout ? QStringLiteral("timeout") : QStringLiteral("cancelled")},
            {QStringLiteral("process_terminated"), true},
            {QStringLiteral("elapsed_ms"), elapsedMs},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), isTimeout
                ? QStringLiteral("B-Rep скрипт превысил таймаут %1 мс и был остановлен.").arg(timeoutMs)
                : QStringLiteral("Выполнение B-Rep скрипта отменено пользователем.")}
        };
    }

    const QByteArray stdoutBytes = proc.readAllStandardOutput();
    const QByteArray stderrBytes = proc.readAllStandardError();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("adapter_failed")},
            {QStringLiteral("exit_code"), proc.exitCode()},
            {QStringLiteral("stderr_tail"), QString::fromUtf8(stderrBytes).trimmed().left(1000)},
            {QStringLiteral("elapsed_ms"), elapsedMs},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("B-Rep адаптер завершился с кодом %1.").arg(proc.exitCode())}
        };
    }

    QByteArray resultBytes;
    if (QFileInfo::exists(resJsonPath)) {
        QFile rf(resJsonPath);
        if (rf.open(QIODevice::ReadOnly)) resultBytes = rf.readAll().trimmed();
    }
    if (resultBytes.isEmpty()) resultBytes = stdoutBytes.trimmed();

    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(resultBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("invalid_adapter_output")},
            {QStringLiteral("elapsed_ms"), elapsedMs},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), QStringLiteral("B-Rep адаптер вернул некорректный JSON (%1).").arg(parseErr.errorString())}
        };
    }

    const QJsonObject adObj = doc.object();
    if (adObj.contains(QStringLiteral("ok")) && !adObj.value(QStringLiteral("ok")).toBool(true)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error_code"), QStringLiteral("adapter_reported_error")},
            {QStringLiteral("elapsed_ms"), elapsedMs},
            {QStringLiteral("adapter"), adapter.toJson()},
            {QStringLiteral("error"), adObj.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка выполнения B-Rep скрипта."))}
        };
    }

    QStringList genFiles;
    QJsonObject resOut = adObj;
    resOut.insert(QStringLiteral("mode"), mode);
    resOut.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(outDir));
    resOut.insert(QStringLiteral("elapsed_ms"), elapsedMs);
    resOut.insert(QStringLiteral("adapter"), adapter.toJson());

    for (const QString &pk : {QStringLiteral("ifc_path"), QStringLiteral("step_path"),
                              QStringLiteral("stl_path"), QStringLiteral("obj_path"),
                              QStringLiteral("dxf_path")}) {
        const QString fp = adObj.value(pk).toString().trimmed();
        if (!fp.isEmpty() && QFileInfo::exists(fp)) {
            genFiles.append(QDir::cleanPath(fp));
        }
    }
    const QString producedIfc = adObj.value(QStringLiteral("ifc_path")).toString().trimmed();
    if (!producedIfc.isEmpty()) {
        resOut.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(producedIfc));
        attachSync2dAndRenders(producedIfc, genFiles, resOut);
    } else if (!genFiles.isEmpty()) {
        resOut.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(genFiles.first()));
    }

    QJsonArray gfArr;
    for (const QString &f : genFiles) gfArr.append(QDir::toNativeSeparators(f));
    resOut.insert(QStringLiteral("generated_files"), gfArr);
    return makeOk(resOut);
}
