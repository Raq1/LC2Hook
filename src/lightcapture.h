#pragma once
// (0.1.5) A diagnostic, off unless LC2Hook.ini has [Debug] LightCapture=1: the lighting the game gives its material
// shaders, logged for the Modding Suite's view of Temple of Osiris (its "game's lighting": the same values in its studio).
// The buffers a draw reads are copied (CopyResource into staging buffers: their contents at that draw) and the
// next frames read the copies and log them ("Light:" lines in LC2Hook.log).
// (0.1.6) Aimed at Lara herself and at the picture's tone mapping (0.1.5 logged the first material draw of each second,
// any object's, and every light in view):
//   - The device's CreatePixelShader hooked from the start (InstallEarly: the shaders' DXBC checksums and code kept), and
//     PSSetShader on the context: which shader a draw has; what it reads and writes asked of the context at a capture
//     (PSGetConstantBuffers / PSGetShaderResources / OMGetRenderTargets: 0.1.5 followed PSSetShaderResources and
//     PSSetConstantBuffers, keeping pointers the game could have released since).
//   - Lara Traditional's own draws known by their shaders' checksums (her head 7006, body 7000, clothes 7003, gear 6919,
//     eyes 2468, hair 7934, as the Suite's toobench dumped them): at her head's draw, once a second, its SceneBuffer (b2),
//     MaterialBuffer (b3) and IrradianceBuffer (b6); at her eyes' (lit by the tiled lights), the lights' records (t53)
//     and counts (b7) with its SceneBuffer; each with the player's position (the instance's +0x10) at that moment and
//     each light's distance from it.
//     (0.1.7) The lights at any draw that reads them (t53: one list a frame) while she is drawn: 0.1.6's eyes' draw never
//     came. How many of each of her draws, logged once a minute.
//     (0.1.8) Every variant of every one of her costume's pixel shaders known (lara_shaders.inc: a library holds up to 16;
//     her eyes and hair were never variant 0): each one's draws counted (logged once a minute), its first draw's textures,
//     targets and blending logged; the lights taken at her own draws lit by them (tiled: the counts in b7; forward:
//     their own list in LightBuffer b4, logged), every record that reaches her when there are no counts.
//   - The attenuation texture (t44) at that draw: 5 s into play and every 30 s after (at most 4), whole, to
//     LC2HookCapture\attenuation_N.bin (its rows' bytes as the texture has them; the log names the format).
//   - The tone mapping: every 15 s in play (at most 8 times), one frame's draws that read a floating-point texture and
//     write an 8-bit target (HDR to the screen's colors): their shader's code to LC2HookCapture\ps_<checksum>.dxbc, their
//     constant buffers and any tiny texture they read (an exposure's luminance) logged.
// Everything on the render thread but CreatePixelShader's bookkeeping (any thread: a lock).
struct ID3D11Device;
struct ID3D11DeviceContext;
namespace LightCapture {
void InstallEarly(void** deviceVtable);           // (0.1.6) from a device of our own, before the game makes its own
void Install(ID3D11Device* device, ID3D11DeviceContext* context);
void BeforeDraw(ID3D11DeviceContext* context);   // (Wireframe's draw hooks call it before each of the game's draws)
void Tick();                                     // once a frame (Present): the copies read and logged
}  // namespace LightCapture
