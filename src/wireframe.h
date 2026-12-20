#pragma once
// (0.1.3) Draw > Draw wireframe, ROTTRFramework's (its DirectX 12 one, eight_weight_patch.cpp) for Direct3D 11: the
// triangles' edges of every geometry draw of the game's (an input layout, a render target, a depth test that writes,
// render target 0 not blended: the level, characters, objects; not the shadow maps, the depth pre-pass, the translucent or
// full-screen passes), drawn again over it in a flat colour (the game's own vertex shaders: the same places). Lines only:
// those draws' surfaces in one flat colour too. The game's immediate context's draws hooked; everything on the render
// thread. On or off is not saved; the options are (LC2Hook.ini [Draw] Wireframe*).
struct ID3D11Device;
struct ID3D11DeviceContext;
namespace Wireframe {
void Install(ID3D11Device* device, ID3D11DeviceContext* context);
void Tick();   // once a frame (Present): the options' shaders made again when they changed
bool Available();
bool Enabled();
void SetEnabled(bool value);
struct Options {
    int style = 0;                                       // 0 over the picture, 1 lines only
    float lineColor[4] = {0.35f, 0.85f, 1.0f, 1.0f};     // linear, before the game's exposure; [3] the opacity
    float fillColor[3] = {0.08f, 0.08f, 0.09f};          // lines only: the surfaces
    bool seeThrough = false;                             // the lines of what is hidden too
    bool backFaces = false;                              // the edges of the triangles facing away too
};
Options GetOptions();
void SetOptions(const Options& options);
const char* Status();
}  // namespace Wireframe
