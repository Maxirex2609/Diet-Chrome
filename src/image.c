#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <string.h>
#include "image.h"

typedef struct {
    HBITMAP hbmp;
    int     w;
    int     h;
} CachedImage;

static IWICImagingFactory *g_wic_factory = NULL;
static CachedImage         g_images[MAX_PAGE_IMAGES];
static int                 g_image_count = 0;

bool image_system_init(void) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        return false;
    }
    hr = CoCreateInstance(
        &CLSID_WICImagingFactory,
        NULL,
        CLSCTX_INPROC_SERVER,
        &IID_IWICImagingFactory,
        (void **)&g_wic_factory
    );
    return SUCCEEDED(hr) && g_wic_factory != NULL;
}

void image_cache_clear(void) {
    for (int i = 0; i < g_image_count; i++) {
        if (g_images[i].hbmp) {
            DeleteObject(g_images[i].hbmp);
            g_images[i].hbmp = NULL;
        }
        g_images[i].w = 0;
        g_images[i].h = 0;
    }
    g_image_count = 0;
}

void image_system_shutdown(void) {
    image_cache_clear();
    if (g_wic_factory) {
        IWICImagingFactory_Release(g_wic_factory);
        g_wic_factory = NULL;
    }
    CoUninitialize();
}

int image_load_from_memory(const uint8_t *data, size_t len, int *out_w, int *out_h) {
    if (!g_wic_factory || !data || len == 0 || g_image_count >= MAX_PAGE_IMAGES) {
        return -1;
    }

    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    HBITMAP hbmp = NULL;
    int result_id = -1;

    if (FAILED(IWICImagingFactory_CreateStream(g_wic_factory, &stream))) goto done;
    if (FAILED(IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)len))) goto done;  
    if (FAILED(IWICImagingFactory_CreateDecoderFromStream(
            g_wic_factory, (IStream *)stream, NULL,
            WICDecodeMetadataCacheOnLoad, &decoder))) goto done;
    if (FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame))) goto done;
    if (FAILED(IWICImagingFactory_CreateFormatConverter(g_wic_factory, &conv))) goto done;
    if (FAILED(IWICFormatConverter_Initialize(
            conv, (IWICBitmapSource *)frame,
            &GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) goto done;

    UINT w = 0, h = 0;
    if (FAILED(IWICFormatConverter_GetSize(conv, &w, &h))) goto done;
    if (w == 0 || h == 0 || w > 4096 || h > 4096) goto done;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = (LONG)w;
    bmi.bmiHeader.biHeight      = -(LONG)h; // Negative = top-down DIB
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    hbmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbmp || !bits) goto done;

    UINT stride   = w * 4;
    UINT buf_size = stride * h;
    if (FAILED(IWICFormatConverter_CopyPixels(conv, NULL, stride, buf_size, (BYTE *)bits))) {
        DeleteObject(hbmp);
        hbmp = NULL;
        goto done;
    }

    result_id = g_image_count++;
    g_images[result_id].hbmp = hbmp;
    g_images[result_id].w    = (int)w;
    g_images[result_id].h    = (int)h;
    if (out_w) *out_w = (int)w;
    if (out_h) *out_h = (int)h;

done:
    if (conv)    IWICFormatConverter_Release(conv);
    if (frame)   IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream)  IWICStream_Release(stream);
    return result_id;
}

bool image_get_bitmap(int id, void **out_hbmp, int *out_w, int *out_h) {
    if (id < 0 || id >= g_image_count || !g_images[id].hbmp) {
        return false;
    }
    if (out_hbmp) *out_hbmp = (void *)g_images[id].hbmp;
    if (out_w)    *out_w    = g_images[id].w;
    if (out_h)    *out_h    = g_images[id].h;
    return true;
}