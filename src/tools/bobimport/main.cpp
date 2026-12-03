// bobimport: writes a bob module of C declarations from headers (design §6.9).
//   bobimport win32.bobimport [-o <dir>]
// writes <module>.bob and one <library>.def per DLL into <dir> (default: the
// manifest's directory). Notes on what was left out go to standard error.

#include "import/headerImporter.h"
#include "import/metadataImporter.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

int usage()
{
    std::cerr << "usage: bobimport <manifest> [-o <dir>]\n"
                 "  reads the headers the manifest names with libclang (or, with a 'metadata' line, the Win32\n"
                 "  metadata) and writes <module>.bob (the bindings) and <library>.def (for llvm-dlltool) into\n"
                 "  <dir>, by default the manifest's directory\n";
    return 2;
}

bool writeFile(const std::filesystem::path& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary);
    out << text;
    return static_cast<bool>(out);
}

}

int main(int argc, char** argv)
{
    std::string manifestPath;
    std::string outputDir;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-o" && i + 1 < argc) {
            outputDir = argv[++i];
        }
        else if (arg == "-h" || arg == "--help") {
            return usage();
        }
        else if (manifestPath.empty()) {
            manifestPath = arg;
        }
        else {
            return usage();
        }
    }
    if (manifestPath.empty()) {
        return usage();
    }
    std::ifstream in(manifestPath, std::ios::binary);
    if (!in) {
        std::cerr << "bobimport: can't read '" << manifestPath << "'\n";
        return 1;
    }
    std::stringstream text;
    text << in.rdbuf();
    std::vector<bob::import::ManifestProblem> problems;
    bob::import::ImportManifest manifest = bob::import::parseManifest(text.str(), problems);
    for (const auto& problem : problems) {
        std::cerr << manifestPath << ":" << problem.line << ": error: " << problem.message << "\n";
    }
    if (!problems.empty()) {
        return 1;
    }
    std::filesystem::path name = std::filesystem::path(manifestPath).filename();
    if (!manifest.metadata.empty()) {
        std::filesystem::path metadata = manifest.metadata;
        if (metadata.is_relative()) {
            metadata = std::filesystem::path(manifestPath).parent_path() / metadata;
        }
        if (!std::filesystem::exists(metadata)) {
            std::cerr << manifestPath << ": error: the metadata '" << metadata.string()
                      << "' doesn't exist (Windows.Win32.winmd from the NuGet package Microsoft.Windows.SDK.Win32Metadata)\n";
            return 1;
        }
        manifest.metadata = metadata.string();
    }
    bob::import::ImportResult result = manifest.metadata.empty() ? bob::import::importHeaders(manifest, name.string())
                                                                  : bob::import::importMetadata(manifest, name.string());
    for (const std::string& note : result.notes) {
        std::cerr << "bobimport: note: " << note << "\n";
    }
    for (const std::string& error : result.errors) {
        std::cerr << "bobimport: error: " << error << "\n";
    }
    if (!result.errors.empty()) {
        return 1;
    }
    std::filesystem::path dir = outputDir.empty() ? std::filesystem::path(manifestPath).parent_path() : std::filesystem::path(outputDir);
    if (!writeFile(dir / (manifest.module + ".bob"), result.moduleSource)) {
        std::cerr << "bobimport: can't write into '" << dir.string() << "'\n";
        return 1;
    }
    for (const auto& library : result.libraries) {
        writeFile(dir / (library.name + ".def"), library.defText);
    }
    std::cerr << "bobimport: " << manifest.module << ".bob: " << result.functionCount << " functions, " << result.recordCount << " records, "
              << result.typeCount << " types, " << result.interfaceCount << " interfaces, " << result.constantCount << " constants ("
              << result.notes.size() << " left out)\n";
    return 0;
}
