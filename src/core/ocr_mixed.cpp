#include "core/ocr_mixed.h"

#include <QJsonArray>
#include <QRect>
#include <algorithm>

struct MixedOcrWord
{
    QString text;
    QRect box;
    double confidence = 0.0;
    QString language;
};

struct MixedOcrCluster
{
    QRect box;
    QList<MixedOcrWord> variants;
};

struct MixedOcrLine
{
    int centerY = 0;
    int height = 0;
    QList<MixedOcrWord> words;
};

bool isCyrillicOcrLanguage(const QString& language)
{
    const QString code = language.toLower();
    return code.startsWith(QStringLiteral("ru"))
        || code.startsWith(QStringLiteral("uk"))
        || code.startsWith(QStringLiteral("be"))
        || code.startsWith(QStringLiteral("bg"))
        || code.startsWith(QStringLiteral("sr"))
        || code.startsWith(QStringLiteral("mk"))
        || code.startsWith(QStringLiteral("kk"))
        || code.startsWith(QStringLiteral("ky"))
        || code.startsWith(QStringLiteral("tt"))
        || code.startsWith(QStringLiteral("ba"))
        || code.startsWith(QStringLiteral("mn"));
}

bool isLatinOcrLanguage(const QString& language)
{
    const QString code = language.toLower();
    static const QStringList prefixes = {
        QStringLiteral("en"), QStringLiteral("de"), QStringLiteral("fr"),
        QStringLiteral("es"), QStringLiteral("it"), QStringLiteral("pt"),
        QStringLiteral("nl"), QStringLiteral("pl"), QStringLiteral("tr"),
        QStringLiteral("vi"), QStringLiteral("id"), QStringLiteral("ms"),
        QStringLiteral("sv"), QStringLiteral("da"), QStringLiteral("no"),
        QStringLiteral("fi"), QStringLiteral("cs"), QStringLiteral("sk"),
        QStringLiteral("hu"), QStringLiteral("ro"), QStringLiteral("ca")
    };
    for (const QString& prefix : prefixes) {
        if (code.startsWith(prefix))
            return true;
    }
    return false;
}

double mixedWordScore(const MixedOcrWord& word)
{
    int cyrillic = 0;
    int latin = 0;
    for (const QChar character : word.text) {
        const uint code = character.unicode();
        if (code >= 0x0400 && code <= 0x04FF)
            ++cyrillic;
        else if ((code >= 0x0041 && code <= 0x005A)
                 || (code >= 0x0061 && code <= 0x007A)
                 || (code >= 0x00C0 && code <= 0x024F))
            ++latin;
    }
    if (cyrillic > 0 && latin > 0)
        return word.confidence;

    double score = word.confidence;
    const bool cyrillicLanguage = isCyrillicOcrLanguage(word.language);
    const bool latinLanguage = isLatinOcrLanguage(word.language);
    if (cyrillic > 0) {
        if (cyrillicLanguage)
            score += 0.04;
        else
            score -= 0.04;
    } else if (latin > 0) {
        if (latinLanguage)
            score += 0.02;
        else if (cyrillicLanguage)
            score -= 0.02;
    }
    return score;
}

bool mixedBoxesOverlap(const QRect& first, const QRect& second)
{
    if (first.isEmpty() || second.isEmpty())
        return false;
    const QRect intersection = first.intersected(second);
    if (intersection.isEmpty())
        return false;
    const qint64 minimumArea = qMin<qint64>(
        qint64(first.width()) * first.height(),
        qint64(second.width()) * second.height());
    const qint64 intersectionArea = qint64(intersection.width()) * intersection.height();
    return minimumArea > 0 && intersectionArea * 100 >= minimumArea * 35;
}

QString mixedJoinLine(const QList<MixedOcrWord>& words)
{
    QString line;
    for (const MixedOcrWord& word : words) {
        const QString text = word.text.trimmed();
        if (text.isEmpty())
            continue;
        const bool punctuation = line.isEmpty() || text.startsWith('.')
            || text.startsWith(',') || text.startsWith(';') || text.startsWith(':')
            || text.startsWith('!') || text.startsWith('?') || text.startsWith(')')
            || text.startsWith(']') || text.startsWith('}');
        if (!line.isEmpty() && !punctuation)
            line += QLatin1Char(' ');
        line += text;
    }
    return line;
}

QJsonObject mergeMixedLanguageResults(
    const QList<QPair<QString, QJsonObject>>& results)
{
    QList<MixedOcrCluster> clusters;
    for (const auto& item : results) {
        const QString language = item.first;
        const QJsonObject result = item.second;
        const QJsonArray words = result.value(QStringLiteral("words")).toArray();
        for (const QJsonValue& value : words) {
            const QJsonObject object = value.toObject();
            MixedOcrWord word;
            word.text = object.value(QStringLiteral("text")).toString().trimmed();
            if (word.text.isEmpty())
                continue;
            const int left = object.value(QStringLiteral("left")).toInt();
            const int top = object.value(QStringLiteral("top")).toInt();
            const int width = object.value(QStringLiteral("width")).toInt();
            const int height = object.value(QStringLiteral("height")).toInt();
            if (width <= 0 || height <= 0)
                continue;
            word.box = QRect(left, top, width, height);
            word.confidence = object.value(QStringLiteral("confidence")).toDouble();
            word.language = language;

            MixedOcrCluster* target = nullptr;
            for (MixedOcrCluster& cluster : clusters) {
                if (mixedBoxesOverlap(cluster.box, word.box)) {
                    target = &cluster;
                    break;
                }
            }
            if (!target) {
                MixedOcrCluster cluster;
                cluster.box = word.box;
                clusters.append(cluster);
                target = &clusters.last();
            }
            target->variants.append(word);
        }
    }

    QList<MixedOcrWord> chosen;
    for (const MixedOcrCluster& cluster : clusters) {
        const MixedOcrWord* best = nullptr;
        double bestScore = -1e9;
        for (const MixedOcrWord& variant : cluster.variants) {
            const double score = mixedWordScore(variant);
            if (!best || score > bestScore) {
                best = &variant;
                bestScore = score;
            }
        }
        if (best)
            chosen.append(*best);
    }
    if (chosen.isEmpty())
        return QJsonObject();

    std::sort(chosen.begin(), chosen.end(), [](const MixedOcrWord& left,
                                               const MixedOcrWord& right) {
        const int leftCenter = left.box.top() + left.box.height() / 2;
        const int rightCenter = right.box.top() + right.box.height() / 2;
        if (leftCenter != rightCenter)
            return leftCenter < rightCenter;
        return left.box.left() < right.box.left();
    });

    QList<MixedOcrLine> lines;
    for (const MixedOcrWord& word : chosen) {
        const int center = word.box.top() + word.box.height() / 2;
        MixedOcrLine* target = nullptr;
        for (MixedOcrLine& line : lines) {
            const int tolerance = qMax(line.height, word.box.height()) * 3 / 5;
            if (qAbs(line.centerY - center) <= tolerance) {
                target = &line;
                break;
            }
        }
        if (!target) {
            MixedOcrLine line;
            line.centerY = center;
            line.height = word.box.height();
            lines.append(line);
            target = &lines.last();
        }
        target->words.append(word);
        target->height = qMax(target->height, word.box.height());
    }
    std::sort(lines.begin(), lines.end(), [](const MixedOcrLine& left,
                                             const MixedOcrLine& right) {
        return left.centerY < right.centerY;
    });

    QString text;
    QJsonArray mergedWords;
    for (MixedOcrLine& line : lines) {
        std::sort(line.words.begin(), line.words.end(),
                  [](const MixedOcrWord& left, const MixedOcrWord& right) {
            return left.box.left() < right.box.left();
        });
        const QString lineText = mixedJoinLine(line.words);
        if (lineText.isEmpty())
            continue;
        if (!text.isEmpty())
            text += QLatin1Char('\n');
        text += lineText;
        for (const MixedOcrWord& word : line.words) {
            QJsonObject entry;
            entry.insert(QStringLiteral("text"), word.text);
            entry.insert(QStringLiteral("left"), word.box.left());
            entry.insert(QStringLiteral("top"), word.box.top());
            entry.insert(QStringLiteral("width"), word.box.width());
            entry.insert(QStringLiteral("height"), word.box.height());
            entry.insert(QStringLiteral("confidence"), word.confidence);
            entry.insert(QStringLiteral("language"), word.language);
            mergedWords.append(entry);
        }
    }

    QJsonArray mergedLines;
    for (const MixedOcrLine& line : lines) {
        if (line.words.isEmpty())
            continue;
        int left = line.words.first().box.left();
        int top = line.words.first().box.top();
        int right = line.words.first().box.right();
        int bottom = line.words.first().box.bottom();
        double weightedConfidence = 0.0;
        int characters = 0;
        for (const MixedOcrWord& word : line.words) {
            left = qMin(left, word.box.left());
            top = qMin(top, word.box.top());
            right = qMax(right, word.box.right());
            bottom = qMax(bottom, word.box.bottom());
            const int length = qMax(1, word.text.size());
            weightedConfidence += word.confidence * length;
            characters += length;
        }
        QJsonObject entry;
        entry.insert(QStringLiteral("text"), mixedJoinLine(line.words));
        entry.insert(QStringLiteral("left"), left);
        entry.insert(QStringLiteral("top"), top);
        entry.insert(QStringLiteral("width"), right - left);
        entry.insert(QStringLiteral("height"), bottom - top);
        entry.insert(QStringLiteral("confidence"),
                     characters > 0 ? weightedConfidence / characters : 0.0);
        mergedLines.append(entry);
    }

    QJsonObject merged;
    merged.insert(QStringLiteral("text"), text);
    merged.insert(QStringLiteral("detected_lang"), QStringLiteral("mixed"));
    if (!mergedWords.isEmpty())
        merged.insert(QStringLiteral("words"), mergedWords);
    if (!mergedLines.isEmpty())
        merged.insert(QStringLiteral("lines"), mergedLines);
    return merged;
}

