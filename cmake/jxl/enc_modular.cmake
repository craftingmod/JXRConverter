# EncodeStream tests channel.empty() even after tokenization. Keep the
# descriptors, but release each worker's planes once its tokens are complete.
jxrc_jxl_source(enc_modular "tokens_[stream_id], &image_widths_[stream_id]));"
    [=[tokens_[stream_id], &image_widths_[stream_id]));
    for (auto& channel : stream_images_[stream_id].channel) {
      channel.plane = ImageI();
    }]=]
    [=[#include "modular/options.h"]=] [=[#include "lib/jxl/modular/options.h"]=])
