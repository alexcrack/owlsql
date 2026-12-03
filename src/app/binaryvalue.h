// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QByteArray>
#include <QObject>
#include <QQmlEngine>
#include <QSize>
#include <QUrl>

namespace owl::app {

// The binary value editor (specs/data-grid.md §6, BLOB editor): one byte value seen as hex
// lines, as text and, when it is a picture, as an image; loaded from and saved to files.
class BinaryValue : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QByteArray bytes READ bytes WRITE setBytes NOTIFY bytesChanged FINAL)
    Q_PROPERTY(qint64 size READ size NOTIFY bytesChanged FINAL)
    Q_PROPERTY(int lineCount READ lineCount NOTIFY bytesChanged FINAL)
    // The image format Qt can read the bytes as ("png", "jpeg", "svg"…); empty when none.
    Q_PROPERTY(QString imageFormat READ imageFormat NOTIFY bytesChanged FINAL)
    Q_PROPERTY(QSize imageSize READ imageSize NOTIFY bytesChanged FINAL)
    // A data: URL of the image for Image.source; empty when not an image.
    Q_PROPERTY(QUrl imageSource READ imageSource NOTIFY bytesChanged FINAL)
    // The bytes are valid UTF-8 (text() decodes Latin-1 otherwise).
    Q_PROPERTY(bool utf8 READ isUtf8 NOTIFY bytesChanged FINAL)
    // Valid UTF-8 without control bytes (tab and line breaks aside): opens as text.
    Q_PROPERTY(bool textLike READ isTextLike NOTIFY bytesChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)

public:
    static constexpr int BytesPerLine = 16;
    static constexpr qint64 MaxFileSize = qint64(64) * 1024 * 1024;
    static constexpr qsizetype MaxTextChars = qsizetype(1024) * 1024;

    explicit BinaryValue(QObject *parent = nullptr);

    QByteArray bytes() const { return m_bytes; }
    void setBytes(const QByteArray &bytes);
    qint64 size() const { return m_bytes.size(); }
    int lineCount() const;
    QString imageFormat() const { return m_imageFormat; }
    QSize imageSize() const { return m_imageSize; }
    QUrl imageSource() const;
    bool isUtf8() const { return m_utf8; }
    bool isTextLike() const { return m_textLike; }
    QString error() const { return m_error; }

    // "00000010  48 65 6c 6c 6f 20 77 6f  72 6c 64 0a              |Hello world.|"
    Q_INVOKABLE QString hexLine(int line) const;
    // The bytes as text (UTF-8, else Latin-1), at most MaxTextChars characters.
    Q_INVOKABLE QString text() const;
    // Replaces the bytes with a file's; false (and `error`) when it can't be read or is larger
    // than MaxFileSize.
    Q_INVOKABLE bool loadFile(const QUrl &file);
    Q_INVOKABLE bool saveFile(const QUrl &file);
    // A file name suffix for Save: the image format, "txt" for text, else "bin".
    Q_INVOKABLE QString suggestedSuffix() const;

signals:
    void bytesChanged();
    void errorChanged();

private:
    void setError(const QString &error);

    QByteArray m_bytes;
    QString m_imageFormat;
    QSize m_imageSize;
    bool m_utf8 = true;
    bool m_textLike = true;
    QString m_error;
};

} // namespace owl::app
