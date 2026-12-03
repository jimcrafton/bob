#pragma once

#include "import/headerImporter.h"

// bobimport's second front end (design §6.9, docs/bobimport.md): Microsoft's Win32
// metadata (Windows.Win32.winmd, read with microsoft/winmd) in, the same kind of bob
// module out. The metadata says what C headers don't: which parameters are outputs
// or may be null, each COM interface's GUID and base, and which handles stand for
// others. COM interfaces become handles with a wrapper message per method.
namespace bob::import {

// `manifest.metadata` must be a path that exists (bobimport resolves it against the manifest).
ImportResult importMetadata(const ImportManifest& manifest, const std::string& manifestName);

}
