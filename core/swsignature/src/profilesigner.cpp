#include "profilesigner.h"

#ifdef ENABLE_CONTROLLERS

#include "swsignature.h"

namespace unrealng::swsignature
{

namespace
{
void Fill(const Signatures& signatures, controllers::ProfileContext& context)
{
    context.signatures = signatures.Keys();
    context.fileSha256 = {signatures.sha256};
    context.fileSet = signatures.FileSet();
}

void Clear(controllers::ProfileContext& context)
{
    context.signatures.clear();
    context.fileSha256.clear();
    context.fileSet.clear();
}
}  // namespace

controllers::ProgramSigner ProfileSigner()
{
    controllers::ProgramSigner signer;
    signer.file = [](const std::string& path, controllers::ProfileContext& context, std::string& error) {
        Clear(context);
        Signatures signatures;
        if (!ComputeFile(path, signatures, error))
            return false;
        Fill(signatures, context);
        return true;
    };
    signer.bytes = [](const uint8_t* data, size_t size, const std::string& name, controllers::ProfileContext& context,
                      std::string& error) {
        Clear(context);
        Signatures signatures;
        if (!Compute(data, size, name, signatures, error))
            return false;
        Fill(signatures, context);
        return true;
    };
    return signer;
}

}  // namespace unrealng::swsignature

#endif  // ENABLE_CONTROLLERS
