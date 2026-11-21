"""Upscale the Android build's shared barrel and prop texture atlas."""

from PIL import Image, ImageFilter
import UnityPy
from UnityPy.export import Texture2DConverter


def upscale_props(parts):
    data = b"".join(part.read_bytes() for part in parts)
    env = UnityPy.load(data)
    atlas = next(obj for obj in env.objects if obj.path_id == 23 and obj.type.name == "Texture2D")
    texture = atlas.read()
    if (texture.m_Name, texture.m_Width, texture.m_Height, texture.m_MipCount) != ("objekty", 256, 256, 9):
        raise ValueError("Unexpected barrel and prop atlas")
    if texture.m_StreamData and texture.m_StreamData.path:
        raise ValueError("Expected an inline prop atlas")

    base = texture.image.resize((512, 512), Image.Resampling.LANCZOS)
    base = base.filter(ImageFilter.UnsharpMask(radius=1.2, percent=125, threshold=3))
    top, format_id = Texture2DConverter.image_to_texture2d(base, texture.m_TextureFormat)
    if format_id != texture.m_TextureFormat or len(top) != 512 * 512 // 2:
        raise ValueError("Expected the original DXT1 texture format")
    texture.image_data = top + texture.get_image_data()
    texture.m_Width = texture.m_Height = 512
    texture.m_MipCount += 1
    texture.m_CompleteImageSize = len(texture.image_data)
    texture.save()

    encoded = atlas.assets_file.save()
    contents = {obj.path_id: obj for obj in UnityPy.load(encoded).objects}
    if len(contents) != len(env.objects):
        raise ValueError("Reserialized asset object count changed")
    for obj in env.objects:
        if obj.path_id != atlas.path_id and obj.get_raw_data() != contents[obj.path_id].get_raw_data():
            raise ValueError(f"Unrelated asset changed, path ID {obj.path_id}")
    decoded = contents[atlas.path_id].read()
    if decoded.image.size != (512, 512) or decoded.get_image_data() != texture.image_data:
        raise ValueError("Reserialized atlas did not round-trip")

    part_size = parts[0].stat().st_size
    result = [encoded[start:start + part_size] for start in range(0, len(encoded), part_size)]
    if len(result) != len(parts):
        raise ValueError("The upgraded atlas must fit the original split file layout")
    return result
