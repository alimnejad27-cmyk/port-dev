#pragma once

/* Small helpers shared by the sources that paint their own text. */

#include <obs-module.h>

#include <QColor>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QHash>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <mutex>

#include "plugin-support.h"

/* An OBS colour setting (0xAABBGGRR) as an opaque QColor. */
inline QColor colorFromObs(long long abgr)
{
	const uint32_t v = (uint32_t)abgr;
	return QColor(v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF);
}

/* The family name of a font file, empty when it cannot be loaded. */
inline QString fontFamilyOfFile(const QString &file)
{
	/* Each font file is registered once; adding it again would pile up copies. */
	static std::mutex fontMutex;
	static QHash<QString, int> loaded;
	std::lock_guard<std::mutex> lock(fontMutex);
	int id = loaded.value(file, -1);
	if (id < 0) {
		id = QFontDatabase::addApplicationFont(file);
		if (id >= 0)
			loaded.insert(file, id);
	}
	const QStringList families = id < 0 ? QStringList() : QFontDatabase::applicationFontFamilies(id);
	if (families.isEmpty()) {
		obs_log(LOG_WARNING, "[Zoominator] could not load font %s", file.toUtf8().constData());
		return QString();
	}
	return families.first();
}

/* The words of a text in as few lines as fit maxWidth. */
inline QStringList wrapWords(const QFontMetricsF &metrics, const QString &text, double maxWidth)
{
	QStringList lines;
	QString line;
	const auto words = text.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
	for (const QString &word : words) {
		const QString longer = line.isEmpty() ? word : line + QLatin1Char(' ') + word;
		if (!line.isEmpty() && metrics.horizontalAdvance(longer) > maxWidth) {
			lines << line;
			line = word;
		} else {
			line = longer;
		}
	}
	if (!line.isEmpty())
		lines << line;
	return lines;
}
