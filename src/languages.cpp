#include "languages.h"

#include <QLocale>
#include <QStringList>
#include <algorithm>

namespace {

// As the model files list them.
const char *const kWhisper = "af am ar as az ba be bg bn bo br bs ca cs cy da de el en es et eu fa fi fo fr gl gu haw ha he hi hr ht hu hy id is it "
                             "ja jw ka kk km kn ko la lb ln lo lt lv mg mi mk ml mn mr ms mt my ne nl nn no oc pa pl ps pt ro ru sa sd si sk sl "
                             "sn so sq sr su sv sw ta te tg th tk tl tr tt uk ur uz vi yi yo yue zh";
const char *const kParakeet = "en de fr es it pt ru uk hr sl lv lt et fi sv da nl pl cs sk hu ro bg el mt";

QString nameOf(const QString &code) {
    // Whisper calls Javanese and Norwegian by codes Qt doesn't know.
    const QLocale::Language language = QLocale::codeToLanguage(code == "jw" ? QString("jv") : code == "no" ? QString("nb") : code);
    if (language == QLocale::AnyLanguage)
        return code;
    QString name = QLocale(language).language() == language ? QLocale(language).nativeLanguageName() : QString();
    // "American English" is just English here, and so on.
    if (name.isEmpty() || code == "en" || code == "es" || code == "pt")
        name = code == "es" ? "español" : code == "pt" ? "português" : QLocale::languageToString(language);
    name[0] = name[0].toUpper();
    return name;
}

} // namespace

QList<Language> languagesOf(const QString &model, const QString &own) {
    QList<Language> languages;
    for (const QString &code : QString(model == "parakeet" ? kParakeet : kWhisper).split(' '))
        languages << Language{code, nameOf(code)};
    const auto rank = [&](const Language &language) { return language.code == own ? 0 : language.code == "en" ? 1 : 2; };
    std::sort(languages.begin(), languages.end(), [&](const Language &a, const Language &b) {
        return rank(a) != rank(b) ? rank(a) < rank(b) : QString::localeAwareCompare(a.name, b.name) < 0;
    });
    return languages;
}
