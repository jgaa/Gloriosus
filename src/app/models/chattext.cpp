#include "chattext.h"

#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <vector>

namespace gloriosus {

void set_chat_markdown(QTextDocument &document, const QString &source)
{
    document.setLayoutEnabled(false);
    const auto features = QTextDocument::MarkdownFeatures{QTextDocument::MarkdownDialectGitHub}
        | QTextDocument::MarkdownNoHTML;
    document.setMarkdown(source, features);

    // Keep image descriptions as text. Model output must never load local files or remote resources.
    struct Image {
        int position;
        int length;
        QString alternative;
    };
    std::vector<Image> images;
    for (auto block = document.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto part = it.fragment();
            const auto format = part.charFormat();
            if (format.isImageFormat()) {
                images.push_back({part.position(), part.length(), format.stringProperty(QTextFormat::ImageAltText)});
            }
        }
    }

    QTextCursor cursor{&document};
    for (auto image = images.crbegin(); image != images.crend(); ++image) {
        cursor.setPosition(image->position);
        cursor.setPosition(image->position + image->length, QTextCursor::KeepAnchor);
        cursor.insertText(image->alternative, QTextCharFormat{});
    }
}

} // namespace gloriosus
