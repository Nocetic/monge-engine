// libslic3r, SVG ayrıştırıcısı nanosvg'yi kullanır ama uygulamasını içermez; Orca'da uygulama
// arayüz kodunda (src/slic3r/GUI/BitmapCache.cpp) derlenir. Monge Core arayüz kodunu bağlamadığı
// için uygulama burada bir kez derlenir.
#define NANOSVG_IMPLEMENTATION
#include "nanosvg/nanosvg.h"
