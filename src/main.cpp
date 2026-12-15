// kfp - ReXGlue Recompiled Project

#include <rex/app/title_app.h>

#include "generated/default/kfp_init.h"

class KfpApp : public rex::app::TitleApp {
 public:
  KfpApp() : TitleApp("kfp", GetRecompiledModule()) {}
};

REX_TITLE_APP(KfpApp)
