#include "joiner.h"

#include <QFileInfo>

void Joiner::measure(const QString &folder, bool timestamps) {
    m_saved.clear();
    auto measured = std::make_shared<std::shared_ptr<Compilation>>();
    auto choices = std::make_shared<QVariantList>();
    m_background.start(
        [=](const std::atomic<bool> &) {
            *measured = std::make_shared<Compilation>(folder, timestamps);
            const qint64 all = (*measured)->tokens();
            for (const qint64 most : {0, 500000, 200000, 100000, 50000})
                if (most < all)
                    *choices << QVariantMap{{"most", most}, {"tokens", most ? most : all}, {"files", (*measured)->files(most)}};
        },
        [=] {
            m_compilation = *measured;
            m_choices = *choices;
            emit changed();
        });
    emit changed();
}

void Joiner::save(double most) {
    if (busy() || !m_compilation)
        return;
    auto paths = std::make_shared<QStringList>();
    auto problem = std::make_shared<QString>();
    m_background.start([=, compilation = m_compilation](const std::atomic<bool> &) { *problem = compilation->write(qint64(most), paths.get()); },
                       [=] {
                           for (const QString &path : std::as_const(*paths))
                               m_saved << QFileInfo(path).fileName();
                           emit changed();
                           if (!problem->isEmpty())
                               emit failed(*problem);
                       });
    emit changed();
}
