#pragma once

#include <QColor>
#include <array>

namespace apium::ui {

struct Colors {
    QColor scene, panel, border, text, secondary, selection, active, wire;
};

inline const QColor accent("#d4040b");
inline const QColor switchThumb(Qt::white);
inline const QColor faceHighlight = QColor::fromRgb(accent.darker(135).rgb());
inline const QColor lightFaceHover("#BCC4CE");
inline const QColor darkFaceHover("#303945");

inline QColor contrastingFaceHover(const QColor &surface)
{
    const float brightness = 0.2126f * surface.redF() + 0.7152f * surface.greenF() + 0.0722f * surface.blueF();
    return brightness < 0.52f ? lightFaceHover : darkFaceHover;
}
struct CubeColors {
    QColor face, alternateFace, grid, label, hover;
    std::array<QColor, 3> axes;
};
inline const CubeColors cube{QColor("#696D76"), QColor("#60636C"), QColor("#8F949E"),
                             QColor("#DBDBDB"), accent,
                             {accent, QColor("#3DD64D"), QColor("#3D75F5")}};
inline const Colors light{QColor("#E7EAEE"), QColor("#FAFBFC"), QColor("#C8CDD5"),
                          QColor("#1B1D21"), QColor("#606873"), QColor("#FFE7E7"),
                          accent, QColor("#393D45")};
inline const Colors dark{QColor("#17191D"), QColor("#24272D"), QColor("#4A505B"),
                         QColor("#F0F5F8"), QColor("#AAB1BE"), QColor("#482629"),
                         accent.lighter(165), QColor("#CAD0DB")};

}
