// wincap: saves one frame of a window to a PNG with Windows Graphics Capture.
// WGC reads the window's own composed surface, so it works for D3D12 and Vulkan
// swapchains and for windows that other windows cover (unlike PrintWindow/BitBlt).
//   wincap.exe <hwnd (decimal or 0x hex)> <out.png>
// Build: tools\vsenv.bat call tools\wincap\build.bat
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;

static int Fail(const char* what, HRESULT hr = 0) {
  std::fprintf(stderr, "wincap: %s (0x%08lX)\n", what, (unsigned long)hr);
  return 1;
}

static bool SavePng(const wchar_t* path, const uint8_t* bgra, UINT w, UINT h, UINT pitch) {
  winrt::com_ptr<IWICImagingFactory> f;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(f.put())))) return false;
  winrt::com_ptr<IWICStream> s;
  winrt::com_ptr<IWICBitmapEncoder> enc;
  winrt::com_ptr<IWICBitmapFrameEncode> fr;
  if (FAILED(f->CreateStream(s.put())) || FAILED(s->InitializeFromFilename(path, GENERIC_WRITE)) ||
      FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, enc.put())) ||
      FAILED(enc->Initialize(s.get(), WICBitmapEncoderNoCache)) ||
      FAILED(enc->CreateNewFrame(fr.put(), nullptr)) || FAILED(fr->Initialize(nullptr)) ||
      FAILED(fr->SetSize(w, h)))
    return false;
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(fr->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA) return false;
  if (FAILED(fr->WritePixels(h, pitch, pitch * h, const_cast<BYTE*>(bgra)))) return false;
  return SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
}

int wmain(int argc, wchar_t** argv) {
  if (argc != 3) return Fail("usage: wincap <hwnd> <out.png>");
  HWND hwnd = (HWND)(uintptr_t)std::wcstoull(argv[1], nullptr, 0);
  if (!IsWindow(hwnd)) return Fail("not a window");
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  winrt::com_ptr<ID3D11Device> dev;
  winrt::com_ptr<ID3D11DeviceContext> ctx;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                 dev.put(), nullptr, ctx.put());
  if (FAILED(hr)) return Fail("D3D11CreateDevice", hr);
  winrt::com_ptr<IInspectable> insp;
  hr = CreateDirect3D11DeviceFromDXGIDevice(dev.as<IDXGIDevice>().get(), insp.put());
  if (FAILED(hr)) return Fail("CreateDirect3D11DeviceFromDXGIDevice", hr);
  auto rtdev = insp.as<wgd::Direct3D11::IDirect3DDevice>();

  auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
  wgc::GraphicsCaptureItem item{nullptr};
  hr = interop->CreateForWindow(hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item));
  if (FAILED(hr)) return Fail("CreateForWindow", hr);

  auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
      rtdev, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, item.Size());
  auto session = pool.CreateCaptureSession(item);
  try { session.IsBorderRequired(false); } catch (...) {}
  try { session.IsCursorCaptureEnabled(false); } catch (...) {}

  HANDLE got = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  wgc::Direct3D11CaptureFrame frame{nullptr};
  pool.FrameArrived([&](auto& p, auto&) {
    if (!frame) { frame = p.TryGetNextFrame(); SetEvent(got); }
  });
  session.StartCapture();
  if (WaitForSingleObject(got, 3000) != WAIT_OBJECT_0) return Fail("no frame within 3 s");

  auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
  winrt::com_ptr<ID3D11Texture2D> tex;
  hr = access->GetInterface(IID_PPV_ARGS(tex.put()));
  if (FAILED(hr)) return Fail("GetInterface", hr);
  D3D11_TEXTURE2D_DESC d{};
  tex->GetDesc(&d);
  d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  d.MiscFlags = 0; d.MipLevels = 1; d.ArraySize = 1;
  winrt::com_ptr<ID3D11Texture2D> stage;
  hr = dev->CreateTexture2D(&d, nullptr, stage.put());
  if (FAILED(hr)) return Fail("CreateTexture2D", hr);
  ctx->CopyResource(stage.get(), tex.get());
  D3D11_MAPPED_SUBRESOURCE m{};
  hr = ctx->Map(stage.get(), 0, D3D11_MAP_READ, 0, &m);
  if (FAILED(hr)) return Fail("Map", hr);
  std::vector<uint8_t> px(size_t(d.Width) * 4 * d.Height);
  for (UINT y = 0; y < d.Height; ++y) {
    const uint8_t* src = (const uint8_t*)m.pData + size_t(y) * m.RowPitch;
    uint8_t* dst = px.data() + size_t(y) * d.Width * 4;
    std::memcpy(dst, src, size_t(d.Width) * 4);
    for (UINT x = 0; x < d.Width; ++x) dst[x * 4 + 3] = 255;  // opaque
  }
  bool ok = SavePng(argv[2], px.data(), d.Width, d.Height, d.Width * 4);
  ctx->Unmap(stage.get(), 0);
  session.Close();
  pool.Close();
  if (!ok) return Fail("PNG write failed");
  std::printf("%ux%u\n", d.Width, d.Height);
  return 0;
}
