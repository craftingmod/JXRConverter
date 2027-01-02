#include "output_file.h"
#include "image_size.h"
#include "raster_resize.h"
#include "hdr_parallel.h"
#include "skcms.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <jpeglib.h>
#include <csetjmp>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace {
struct JpegState {
    jpeg_decompress_struct decoder{};
    jpeg_error_mgr error{};
    std::jmp_buf jump;
    char message[JMSG_LENGTH_MAX]{};
    ~JpegState() { jpeg_destroy_decompress(&decoder); }
};
void jpeg_failure(j_common_ptr info) {
    auto* state=static_cast<JpegState*>(info->client_data);
    info->err->format_message(info,state->message);
    std::longjmp(state->jump,1);
}
}

RegularImage decode_jpeg(const uint8_t* data,size_t size,bool metadata_only,bool native_color,unsigned max_edge) {
    return decode_jpeg_rows(data,size,metadata_only,native_color,nullptr,max_edge);
}

RegularImage decode_jpeg_rows(const uint8_t* data,size_t size,bool metadata_only,bool native_color,
                              RasterResize* resize,unsigned max_edge) {
    // Keep all objects alive across libjpeg's setjmp error boundary. In
    // particular, never longjmp across a locally constructed scanline vector.
    auto state=std::make_unique<JpegState>();
    auto raster=std::make_unique<RegularImage>();
    auto& image=*raster;image.format="JPEG";
    auto& decoder=state->decoder;
    decoder.err=jpeg_std_error(&state->error);state->error.error_exit=jpeg_failure;
    decoder.client_data=state.get();
    if(setjmp(state->jump))throw std::runtime_error(std::string("JPEG decode failed: ")+state->message);
    jpeg_create_decompress(&decoder);
    jpeg_mem_src(&decoder,data,size);
    jpeg_save_markers(&decoder,JPEG_APP0+1,0xffff);
    if(jpeg_read_header(&decoder,TRUE)!=JPEG_HEADER_OK)throw std::runtime_error("Invalid JPEG header");
    image.width=decoder.image_width;image.height=decoder.image_height;
    image.gray=decoder.num_components==1;
    image.cmyk=decoder.jpeg_color_space==JCS_CMYK||decoder.jpeg_color_space==JCS_YCCK;
    if(!image.width||!image.height||!fits_working_image(image.width,image.height))
        throw std::runtime_error("JPEG dimensions exceed limit");
    if(decoder.data_precision!=8)throw std::runtime_error("Unsupported JPEG sample precision");
    image.icc=source_jpeg_icc(data,size);
    for(auto* marker=decoder.marker_list;marker;marker=marker->next)
        if(marker->data_length>=6&&!std::memcmp(marker->data,"Exif\0\0",6)) {
            image.exif.assign(marker->data+6,marker->data+marker->data_length);break;
        }
    image.orientation=regular_orientation(image.exif);
    if(metadata_only)return std::move(image);
    const bool cmyk=image.cmyk;
    decoder.out_color_space=cmyk?JCS_CMYK:native_color?(decoder.num_components==1?JCS_GRAYSCALE:JCS_RGB):JCS_EXT_RGBA;
    const unsigned source_edge=std::max(image.width,image.height);
    if(max_edge && max_edge<source_edge) {
        const unsigned target_short=std::max(1u,unsigned(uint64_t(std::min(image.width,image.height))*max_edge/source_edge));
        // Leave at least 1.5x headroom for the final filter and preserve the
        // output dimensions calculated from the original aspect ratio.
        for(unsigned denominator:{8u,4u,2u}) {
            decoder.scale_num=1;
            decoder.scale_denom=denominator;
            jpeg_calc_output_dimensions(&decoder);
            const unsigned edge=std::max(decoder.output_width,decoder.output_height);
            const unsigned short_edge=std::min(decoder.output_width,decoder.output_height);
            if(uint64_t(edge)*2>=uint64_t(max_edge)*3 &&
               std::max(1u,unsigned(uint64_t(short_edge)*max_edge/edge))==target_short)break;
            decoder.scale_denom=1;
        }
    }
    jpeg_start_decompress(&decoder);
    image.width=decoder.output_width;image.height=decoder.output_height;
    image.channels=decoder.output_components;image.cmyk=cmyk&&native_color;
    const bool stream=resize&&!cmyk&&!native_color&&resize->start(image);
    image.pixels.resize(size_t(image.width)*(stream?1:image.height)*image.channels);
    while(decoder.output_scanline<decoder.output_height) {
        const unsigned y=decoder.output_scanline;
        JSAMPROW row=image.pixels.data()+size_t(stream?0:y)*image.width*image.channels;
        if(jpeg_read_scanlines(&decoder,&row,1)!=1)throw std::runtime_error("Truncated JPEG pixels");
        if(stream)resize->add(image,y);
    }
    jpeg_finish_decompress(&decoder);
    if(cmyk) {
        // skcms accepts inverted CMYK (as emitted by Adobe JPEGs). Normalize
        // conventional CMYK to that convention before either color path.
        if(!decoder.saw_Adobe_marker)for(auto& v:image.pixels)v=255-v;
        if(native_color)return std::move(image);
        if(!image.icc.empty()) {
            skcms_ICCProfile source;
            if(!skcms_Parse(image.icc.data(),image.icc.size(),&source)||source.data_color_space!=skcms_Signature_CMYK)
                throw std::runtime_error("Invalid CMYK JPEG ICC profile");
            if(!skcms_Transform(image.pixels.data(),skcms_PixelFormat_RGBA_8888,skcms_AlphaFormat_Unpremul,&source,
                               image.pixels.data(),skcms_PixelFormat_RGBA_8888,skcms_AlphaFormat_Opaque,skcms_sRGB_profile(),size_t(image.width)*image.height))
                throw std::runtime_error("CMYK JPEG color transform failed");
            // Pixels are now sRGB; never attach the original four-channel ICC.
            image.icc.clear();
        } else {
            for(size_t i=0;i<image.pixels.size();i+=4) {
                const unsigned black=image.pixels[i+3];
                for(unsigned c=0;c<3;++c)image.pixels[i+c]=(unsigned(image.pixels[i+c])*black+127)/255;
                image.pixels[i+3]=255;
            }
        }
    }
    return std::move(image);
}

namespace {
struct JpegWriter {
    jpeg_compress_struct encoder{};
    jpeg_error_mgr error{};
    std::jmp_buf jump;
    FILE* file=nullptr;
    unsigned char* mem_data=nullptr;
    unsigned long mem_size=0;
    std::vector<uint8_t> row;
    ~JpegWriter() { jpeg_destroy_compress(&encoder);if(file)std::fclose(file);std::free(mem_data); }
};
void jpeg_write_failure(j_common_ptr info) {
    std::longjmp(static_cast<JpegWriter*>(info->client_data)->jump,1);
}
}
int encode_cmyk_jpeg(unsigned w,unsigned h,const uint8_t* pixels,const StillSourceColor& color,const char* path,StillEncodeQuality quality) {
    auto* mem_out = active_memory_output();
    auto state=std::make_unique<JpegWriter>();auto& encoder=state->encoder;
    encoder.err=jpeg_std_error(&state->error);state->error.error_exit=jpeg_write_failure;encoder.client_data=state.get();
    if(setjmp(state->jump))return -86;
    jpeg_create_compress(&encoder);
    if(mem_out) {
        jpeg_mem_dest(&encoder,&state->mem_data,&state->mem_size);
    } else {
        state->file=open_output_file(path);if(!state->file)return -83;
        jpeg_stdio_dest(&encoder,state->file);
    }
    encoder.image_width=w;encoder.image_height=h;encoder.input_components=4;encoder.in_color_space=JCS_CMYK;
    jpeg_set_defaults(&encoder);jpeg_set_quality(&encoder,quality.jpeg(),TRUE);
    if(color.bits>8)state->row.resize(size_t(w)*4);
    jpeg_start_compress(&encoder,TRUE);
    if(color.icc_size)jpeg_write_icc_profile(&encoder,color.icc,static_cast<unsigned>(color.icc_size));
    if(quality.exif_size) {
        if(quality.exif_size>65527)return -87;
        // Scratch storage lives in libjpeg's pool, outside the longjmp stack.
        auto* exif=static_cast<JOCTET*>(encoder.mem->alloc_small(reinterpret_cast<j_common_ptr>(&encoder),JPOOL_IMAGE,quality.exif_size+6));
        std::memcpy(exif,"Exif\0\0",6);std::memcpy(exif+6,quality.exif,quality.exif_size);
        jpeg_write_marker(&encoder,JPEG_APP0+1,exif,static_cast<unsigned>(quality.exif_size+6));
    }
    while(encoder.next_scanline<h) {
        const size_t at=size_t(encoder.next_scanline)*w*4;
        JSAMPROW row=const_cast<JSAMPROW>(pixels+at);
        if(color.bits>8) {
            for(size_t c=0;c<size_t(w)*4;++c) {
                uint16_t value;std::memcpy(&value,pixels+(at+c)*2,2);
                state->row[c]=static_cast<uint8_t>((unsigned(value)*255+32767)/65535);
            }
            row=state->row.data();
        }
        jpeg_write_scanlines(&encoder,&row,1);
    }
    jpeg_finish_compress(&encoder);
    if(mem_out) {
        if(state->mem_data && state->mem_size)
            mem_out->insert(mem_out->end(),state->mem_data,state->mem_data+state->mem_size);
        return 1;
    }
    const bool wrote=std::ferror(state->file)==0;
    const bool closed=std::fclose(state->file)==0;state->file=nullptr;
    return wrote&&closed?1:-83;
}

bool normalize_jpeg_coefficients(const uint8_t* data,size_t size,std::vector<uint8_t>& out) {
    out.clear();
    if(!data||!size)return false;
    auto dec=std::make_unique<JpegState>();
    auto enc=std::make_unique<JpegWriter>();
    auto& src=dec->decoder;
    auto& dst=enc->encoder;
    src.err=jpeg_std_error(&dec->error);dec->error.error_exit=jpeg_failure;src.client_data=dec.get();
    dst.err=jpeg_std_error(&enc->error);enc->error.error_exit=jpeg_write_failure;dst.client_data=enc.get();
    if(setjmp(dec->jump)||setjmp(enc->jump)) {
        out.clear();
        return false;
    }
    jpeg_create_decompress(&src);
    jpeg_mem_src(&src,data,size);
    jpeg_save_markers(&src,JPEG_APP0+1,0xffff);
    jpeg_save_markers(&src,JPEG_APP0+2,0xffff);
    if(jpeg_read_header(&src,TRUE)!=JPEG_HEADER_OK)return false;
    if(src.data_precision!=8||src.jpeg_color_space==JCS_CMYK||src.jpeg_color_space==JCS_YCCK||
       !src.image_width||!src.image_height||!fits_working_image(src.image_width,src.image_height)) {
        return false;
    }
    jvirt_barray_ptr* coeffs=jpeg_read_coefficients(&src);
    if(!coeffs)return false;
    jpeg_create_compress(&dst);
    jpeg_mem_dest(&dst,&enc->mem_data,&enc->mem_size);
    jpeg_copy_critical_parameters(&src,&dst);
    dst.optimize_coding=FALSE;
    jpeg_write_coefficients(&dst,coeffs);
    for(auto* marker=src.marker_list;marker;marker=marker->next) {
        const bool is_exif=marker->marker==JPEG_APP0+1&&marker->data_length>=6&&!std::memcmp(marker->data,"Exif\0\0",6);
        const bool is_icc=marker->marker==JPEG_APP0+2&&marker->data_length>=14&&!std::memcmp(marker->data,"ICC_PROFILE\0",12);
        if(is_exif||is_icc)jpeg_write_marker(&dst,marker->marker,marker->data,marker->data_length);
    }
    jpeg_finish_compress(&dst);
    jpeg_finish_decompress(&src);
    if(!enc->mem_data||!enc->mem_size)return false;
    out.assign(enc->mem_data,enc->mem_data+enc->mem_size);
    return true;
}

struct JpegStripDecoder::Impl {
    jpeg_decompress_struct decoder{};
    jpeg_error_mgr error{};
    std::jmp_buf jump;
    char message[JMSG_LENGTH_MAX]{};
    bool created = false;
    bool started = false;
    RegularImage meta;
    RasterTransform transform;
    uhdr_color_gamut_t gamut = UHDR_CG_BT_709;
    bool has_icc = false;
    std::array<float, 256> srgb_lut{};
    mutable std::vector<uint8_t> raw_strip;
    mutable std::vector<uint8_t> skip_row;
    static void error_exit(j_common_ptr info) {
        auto* state = static_cast<Impl*>(info->client_data);
        info->err->format_message(info, state->message);
        std::longjmp(state->jump, 1);
    }
    ~Impl() {
        if (created) jpeg_destroy_decompress(&decoder);
    }
};

JpegStripDecoder::JpegStripDecoder() = default;
JpegStripDecoder::~JpegStripDecoder() = default;
JpegStripDecoder::JpegStripDecoder(JpegStripDecoder&&) noexcept = default;
JpegStripDecoder& JpegStripDecoder::operator=(JpegStripDecoder&&) noexcept = default;

bool JpegStripDecoder::init(const uint8_t* data, size_t size, std::vector<uint8_t>* out_exif) {
    impl_.reset();
    if (!data || !size) return false;
    auto state = std::make_unique<Impl>();
    state->decoder.err = jpeg_std_error(&state->error);
    state->error.error_exit = Impl::error_exit;
    state->decoder.client_data = state.get();
    if (setjmp(state->jump)) return false;
    jpeg_create_decompress(&state->decoder);
    state->created = true;
    jpeg_mem_src(&state->decoder, data, size);
    jpeg_save_markers(&state->decoder, JPEG_APP0 + 1, 0xffff);
    if (jpeg_read_header(&state->decoder, TRUE) != JPEG_HEADER_OK) return false;
    state->meta.format = "JPEG";
    state->meta.width = state->decoder.image_width;
    state->meta.height = state->decoder.image_height;
    state->meta.gray = state->decoder.num_components == 1;
    state->meta.cmyk = state->decoder.jpeg_color_space == JCS_CMYK || state->decoder.jpeg_color_space == JCS_YCCK;
    if (state->meta.cmyk || state->decoder.data_precision != 8 ||
        !state->meta.width || !state->meta.height ||
        !fits_working_image(state->meta.width, state->meta.height)) {
        return false;
    }
    state->meta.icc = source_jpeg_icc(data, size);
    for (auto* marker = state->decoder.marker_list; marker; marker = marker->next) {
        if (marker->data_length >= 6 && !std::memcmp(marker->data, "Exif\0\0", 6)) {
            state->meta.exif.assign(marker->data + 6, marker->data + marker->data_length);
            break;
        }
    }
    state->meta.orientation = regular_orientation(state->meta.exif);
    if (state->meta.orientation < 1 || state->meta.orientation > 8) return false;
    if (out_exif) *out_exif = state->meta.exif;
    if (!state->meta.icc.empty()) {
        try {
            state->transform.prepare(state->meta, state->gamut);
            state->has_icc = true;
        } catch (...) {
            return false;
        }
    } else {
        state->gamut = UHDR_CG_BT_709;
        state->has_icc = false;
        const skcms_TransferFunction* srgb = skcms_sRGB_TransferFunction();
        for (unsigned i = 0; i < 256; ++i) {
            state->srgb_lut[i] = skcms_TransferFunction_eval(srgb, i / 255.f);
        }
    }
    state->decoder.out_color_space = JCS_EXT_RGBA;
    jpeg_start_decompress(&state->decoder);
    state->started = true;
    state->meta.width = state->decoder.output_width;
    state->meta.height = state->decoder.output_height;
    impl_ = std::move(state);
    return true;
}

unsigned JpegStripDecoder::width() const { return impl_ ? impl_->meta.width : 0; }
unsigned JpegStripDecoder::height() const { return impl_ ? impl_->meta.height : 0; }
unsigned JpegStripDecoder::orientation() const { return impl_ ? impl_->meta.orientation : 1; }
uhdr_color_gamut_t JpegStripDecoder::gamut() const { return impl_ ? impl_->gamut : UHDR_CG_BT_709; }

bool JpegStripDecoder::read_strip(unsigned y0, unsigned rows, std::vector<float>& strip) const {
    if (!impl_ || !impl_->started || !rows) return false;
    auto& s = *impl_;
    if (y0 >= s.meta.height || rows > s.meta.height - y0) return false;
    if (y0 < s.decoder.output_scanline) return false;
    if (setjmp(s.jump)) return false;
    const size_t row_bytes = size_t(s.meta.width) * 4;
    if (s.decoder.output_scanline < y0) {
        s.skip_row.resize(row_bytes);
        while (s.decoder.output_scanline < y0) {
            JSAMPROW row = s.skip_row.data();
            if (jpeg_read_scanlines(&s.decoder, &row, 1) != 1) return false;
        }
    }
    s.raw_strip.resize(row_bytes * rows);
    for (unsigned dy = 0; dy < rows; ++dy) {
        JSAMPROW row = s.raw_strip.data() + size_t(dy) * row_bytes;
        if (jpeg_read_scanlines(&s.decoder, &row, 1) != 1) return false;
    }
    strip.resize(row_bytes * rows);
    const unsigned w = s.meta.width;
    const unsigned jobs = hdr_pixel_jobs(size_t(w) * rows);
    if (!s.has_icc) {
        hdr_parallel_pixels(rows, jobs, [&](size_t begin, size_t end, unsigned) {
            for (size_t dy = begin; dy < end; ++dy) {
                const uint8_t* src = s.raw_strip.data() + dy * row_bytes;
                float* dst = strip.data() + dy * row_bytes;
                for (unsigned x = 0; x < w; ++x) {
                    const size_t i = size_t(x) * 4;
                    dst[i + 0] = s.srgb_lut[src[i + 0]];
                    dst[i + 1] = s.srgb_lut[src[i + 1]];
                    dst[i + 2] = s.srgb_lut[src[i + 2]];
                    dst[i + 3] = 1.f;
                }
            }
        });
    } else {
        std::atomic_bool ok{true};
        hdr_parallel_pixels(rows, jobs, [&](size_t begin, size_t end, unsigned) {
            const size_t offset = begin * row_bytes;
            const size_t count = (end - begin) * w;
            if (!skcms_Transform(s.raw_strip.data() + offset, skcms_PixelFormat_RGBA_8888, skcms_AlphaFormat_Unpremul, &s.transform.source,
                                 strip.data() + offset, skcms_PixelFormat_RGBA_ffff, skcms_AlphaFormat_Unpremul, &s.transform.destination, count)) {
                ok = false;
            }
        });
        if (!ok) return false;
    }
    return true;
}
