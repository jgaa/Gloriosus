#include "qmltypes.h"
#include "chattext.h"

#include <QTextDocument>

namespace gloriosus {

QString ChatMarkdown::render(const QString &source, const QFont &font) const
{
    if (source.isEmpty())
        return {};

    QTextDocument document;
    document.setDefaultFont(font);
    set_chat_markdown(document, source);
    return document.toHtml();
}

} // namespace gloriosus
