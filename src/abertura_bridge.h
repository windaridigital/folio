#pragma once

class Windows;

// Optional Abertura MCP bridge exposing Folio's live navigation state and
// semantic actions (`org.abertura.trait.navigator.v1`) over a private Unix
// Domain Socket with zero screenshots.
namespace AberturaBridge {
void registerOn(Windows *windows);
}
