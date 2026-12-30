#pragma once

#include "../Api/RuntimeResourceApi.h"
#include "GRHIApi.h"
#include <algorithm>
#include <limits>
#include <span>
#include <vector>

namespace GRuntime {
template<class TextureData>
GRHI::TextureDesc PreparedTextureDescription(const TextureData& data) {
    GRHI::TextureDesc description;
    description.Width=data.Width;
    description.Height=data.Height;
    description.Format=data.Format==TexturePixelFormat::RGBA16Float?GRHI::TextureFormat::RGBA16_Float:
        data.SRGB?GRHI::TextureFormat::RGBA8_UNorm_sRGB:GRHI::TextureFormat::RGBA8_UNorm;
    description.Usage=GRHI::TextureUsage::Sampled;
    description.MipLevels=data.MipLevels;
    description.Dimension=data.Dimension==TextureDimension::Cube?GRHI::TextureDimension::Cube:GRHI::TextureDimension::Texture2D;
    return description;
}

struct TextureUploadProgress {
    std::size_t Subresource=0;
    std::uint32_t Row=0;
    std::uint64_t Bytes=0;
};
enum class TextureUploadResult { Complete, Pending, Invalid, Failed };

// The caller validated the complete mip/layer layout. Use the actual borrowed
// byte range for all address calculations, including a partially uploaded mip.
// Report progress only for a successful call. A device failure can leave some
// rows written, so the caller must discard that unpublished target.
inline TextureUploadResult UploadPreparedRows(GRHI::IDevice& device,GRHI::ITexture* target,
    std::span<const TextureSubresource> layout,std::span<const std::uint8_t> pixels,
    TextureUploadProgress& progress,std::uint64_t budget=std::numeric_limits<std::uint64_t>::max()) {
    auto index=progress.Subresource;
    auto row=progress.Row;
    progress.Bytes=0;
    if(!target||index>=layout.size()||layout.size()>std::numeric_limits<std::uint32_t>::max())
        return TextureUploadResult::Invalid;
    auto remaining=budget;
    GRHI::TextureRowUpload first;
    std::vector<GRHI::TextureRowUpload> batch;
    while(index<layout.size()) {
        const auto& sub=layout[index];
        if(!sub.RowPitch||row>=sub.Height||sub.Offset>pixels.size()||
           sub.Height>(pixels.size()-sub.Offset)/sub.RowPitch)return TextureUploadResult::Invalid;
        if(remaining<sub.RowPitch)break;
        const auto count=static_cast<std::uint32_t>(std::min<std::uint64_t>(
            sub.Height-row,remaining/sub.RowPitch));
        const auto offset=static_cast<std::size_t>(sub.Offset)+std::size_t(row)*sub.RowPitch;
        const auto bytes=std::size_t(count)*sub.RowPitch;
        const GRHI::TextureRowUpload segment{sub.MipLevel,sub.ArrayLayer,row,count,
            {pixels.data()+offset,bytes,sub.RowPitch}};
        if(index==progress.Subresource)first=segment;
        else {
            if(batch.empty()) {
                batch.reserve(layout.size()-progress.Subresource);
                batch.push_back(first);
            }
            batch.push_back(segment);
        }
        remaining-=bytes;
        row+=count;
        if(row<sub.Height)break;
        row=0;
        ++index;
    }
    if(!first.RowCount)return TextureUploadResult::Pending;
    const bool ok=batch.empty()?
        device.UploadTextureSubresourceRows(target,first.MipLevel,first.ArrayLayer,first.FirstRow,first.RowCount,first.Data):
        device.UploadTextureBatch(target,batch.data(),static_cast<std::uint32_t>(batch.size()));
    if(!ok)return TextureUploadResult::Failed;
    progress={index,row,budget-remaining};
    return index==layout.size()?TextureUploadResult::Complete:TextureUploadResult::Pending;
}
}
