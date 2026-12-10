// PNG images embedded in FoxPlay.exe (RCDATA) -> D3D11 textures for the UI.
#pragma once

#include <d3d11.h>
#include <imgui.h>

namespace fp {

enum ImageId { IMG_LOGO_96 = 101, IMG_LOGO_256 = 102, IMG_CONTROLLER = 103 };

struct UiImage
{
	ID3D11ShaderResourceView *srv = nullptr;
	int w = 0, h = 0;
	ImTextureID Id() const { return (ImTextureID)(intptr_t)srv; }
	explicit operator bool() const { return srv != nullptr; }
};

bool LoadUiImages(ID3D11Device *device);
void FreeUiImages();
const UiImage &GetUiImage(ImageId id);
// The same image pre-shrunk (area-averaged) to exactly w x h pixels: crisp, smooth edges when drawn at that size
const UiImage &GetUiImageSized(ImageId id, int w, int h);

} // namespace fp
