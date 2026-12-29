use super::*;

fn bounds(buffer: &Buffer, offset: u64, bytes: u64) -> bool {
    offset
        .checked_add(bytes)
        .is_some_and(|end| end <= buffer.size)
}
fn copy_source() -> BufferState {
    buffer_access(
        vk::PipelineStageFlags2::COPY,
        vk::AccessFlags2::TRANSFER_READ,
    )
}
fn copy_destination() -> BufferState {
    buffer_access(
        vk::PipelineStageFlags2::COPY,
        vk::AccessFlags2::TRANSFER_WRITE,
    )
}
fn image_source() -> TextureState {
    image_access(
        vk::PipelineStageFlags2::COPY,
        vk::AccessFlags2::TRANSFER_READ,
        vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
    )
}
fn image_destination() -> TextureState {
    image_access(
        vk::PipelineStageFlags2::COPY,
        vk::AccessFlags2::TRANSFER_WRITE,
        vk::ImageLayout::TRANSFER_DST_OPTIMAL,
    )
}

#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderClearBuffer(
    h: At1VkEncoder,
    b: At1VkBuffer,
    offset: u64,
    size: u64,
) {
    let encoder = ref_handle::<Encoder, _>(h);
    let Some(state) = encoder.outside_pass() else {
        return;
    };
    if b.is_null() {
        state.failed = true;
        fail(&encoder.device, "Missing buffer to clear");
        return;
    }
    let buffer = ref_handle::<Buffer, _>(b);
    let size = if size == u64::MAX {
        buffer.size.saturating_sub(offset)
    } else {
        size
    };
    if !same_device(&encoder.device, &buffer.device)
        || !bounds(buffer, offset, size)
        || offset % 4 != 0
        || size % 4 != 0
        || buffer.usage & At1VkBufferUsage_TransferDst == 0
    {
        state.failed = true;
        fail(&encoder.device, "Invalid buffer clear");
        return;
    }
    if size == 0 {
        return;
    }
    state.use_buffer(
        buffer,
        buffer_access(
            vk::PipelineStageFlags2::CLEAR,
            vk::AccessFlags2::TRANSFER_WRITE,
        ));
    state.emit_access_barriers(AccessDomain::Explicit);
    state.emit(Command::Fill(buffer.raw, offset, size));
    state.end_access();
}
#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderCopyBufferToBuffer(
    h: At1VkEncoder,
    src: At1VkBuffer,
    src_offset: u64,
    dst: At1VkBuffer,
    dst_offset: u64,
    bytes: u64,
) {
    let encoder = ref_handle::<Encoder, _>(h);
    let Some(state) = encoder.outside_pass() else {
        return;
    };
    if src.is_null() || dst.is_null() {
        state.failed = true;
        fail(&encoder.device, "Missing buffer copy resource");
        return;
    }
    let source = ref_handle::<Buffer, _>(src);
    let destination = ref_handle::<Buffer, _>(dst);
    if !same_device(&encoder.device, &source.device)
        || !same_device(&encoder.device, &destination.device)
        || (ptr::eq(source, destination) && src_offset.abs_diff(dst_offset) < bytes)
        || !bounds(source, src_offset, bytes)
        || !bounds(destination, dst_offset, bytes)
        || source.usage & At1VkBufferUsage_TransferSrc == 0
        || destination.usage & At1VkBufferUsage_TransferDst == 0
    {
        state.failed = true;
        fail(&encoder.device, "Invalid buffer copy");
        return;
    }
    if bytes == 0 {
        return;
    }
    if ptr::eq(source, destination) {
        // The hazard tracker owns one state per buffer, even for disjoint ranges.
        state.use_buffer(source, buffer_access(vk::PipelineStageFlags2::COPY,
            vk::AccessFlags2::TRANSFER_READ | vk::AccessFlags2::TRANSFER_WRITE));
    } else {
        state.use_buffer(source, copy_source());
        state.use_buffer(destination, copy_destination());
    }
    state.emit_access_barriers(AccessDomain::Explicit);
    state.emit(Command::CopyBuffer(source.raw, destination.raw,
        vk::BufferCopy { src_offset, dst_offset, size: bytes }));
    state.end_access();
}

// The caller owns the handles through validation. Only the encoder retains
// resources, when the complete copy has passed validation.
struct ImageRegion<'a> {
    texture: &'a Texture,
    region: vk::BufferImageCopy,
}

impl ImageRegion<'_> {
    fn range(&self) -> vk::ImageSubresourceRange {
        let layers = self.region.image_subresource;
        vk::ImageSubresourceRange::default()
            .aspect_mask(layers.aspect_mask)
            .base_mip_level(layers.mip_level)
            .level_count(1)
            .base_array_layer(layers.base_array_layer)
            .layer_count(layers.layer_count)
    }
}

unsafe fn image_region<'a>(
    info: &'a At1VkImageSlice,
    extent: &At1VkImageSize,
) -> Result<ImageRegion<'a>, &'static str> {
    let texture = info.texture.cast::<Texture>().as_ref().ok_or("Missing texture in copy")?;
    if info.mipLevel >= texture.mip_count
        || extent.width == 0
        || extent.height == 0
        || extent.layers == 0
    {
        return Err("Invalid image copy mip, samples or extent");
    }
    let width = (texture.size.width >> info.mipLevel).max(1);
    let height = (texture.size.height >> info.mipLevel).max(1);
    let fits = |offset: u32, length: u32, bound: u32| {
        offset.checked_add(length).is_some_and(|end| end <= bound)
    };
    if !fits(info.origin.x, extent.width, width)
        || !fits(info.origin.y, extent.height, height)
        || !fits(info.baseArrayLayer, extent.layers, texture.layers)
    {
        return Err("Image copy out of bounds");
    }
    let all = convert::aspects(texture.format);
    let aspect = if info.aspect == 0 { all } else { vk::ImageAspectFlags::from_raw(info.aspect) };
    if !all.contains(aspect) || aspect.as_raw().count_ones() != 1 {
        return Err("Image copy must select a supported single aspect");
    }
    let (bw, bh, _) = convert::block_info(texture.format).ok_or("Unsupported image copy format")?;
    if info.origin.x % bw != 0
        || info.origin.y % bh != 0
        || (extent.width % bw != 0 && info.origin.x + extent.width != width)
        || (extent.height % bh != 0 && info.origin.y + extent.height != height)
    {
        return Err("Compressed image copy has unaligned block bounds");
    }
    let region = vk::BufferImageCopy::default()
        .image_subresource(
            vk::ImageSubresourceLayers::default()
                .aspect_mask(aspect)
                .mip_level(info.mipLevel)
                .base_array_layer(info.baseArrayLayer)
                .layer_count(extent.layers),
        )
        .image_offset(vk::Offset3D {
            x: info.origin.x as i32,
            y: info.origin.y as i32,
            z: 0,
        })
        .image_extent(vk::Extent3D {
            width: extent.width,
            height: extent.height,
            depth: 1,
        });
    Ok(ImageRegion { texture, region })
}

struct ImageRows {
    row: u64,
    rows: u64,
    stride: u64,
    image_rows: u64,
    layers: u64,
    alignment: u64,
    bytes: u64,
}

impl ImageRows {
    // Only host uploads pass here. The checked source footprint includes gaps
    // between rows or layers, but the staging allocation holds just the texels.
    unsafe fn stage(&self, batch: &mut UploadBatch, device: &Arc<Device>, src: *const u8)
        -> Result<(vk::Buffer, u64), String>
    {
        let bytes = self.row * self.rows * self.layers;
        batch.stage_with(device, bytes, self.alignment, |mut dst| {
            if bytes == self.bytes {
                return ptr::copy_nonoverlapping(src, dst, bytes as usize);
            }
            for layer in 0..self.layers {
                for y in 0..self.rows {
                    let start = (layer * self.image_rows + y) * self.stride;
                    ptr::copy_nonoverlapping(src.add(start as usize), dst, self.row as usize);
                    dst = dst.add(self.row as usize);
                }
            }
        })
    }
}

fn image_rows(
    region: &vk::BufferImageCopy,
    format: vk::Format,
    layout: &At1VkBufferPitch,
    available: u64,
) -> Result<ImageRows, &'static str> {
    let (bw, bh, mut block) = convert::block_info(format).ok_or("Unsupported image copy format")?;
    if region.image_subresource.aspect_mask == vk::ImageAspectFlags::STENCIL {
        block = 1;
    }
    let width = region.image_extent.width;
    let height = region.image_extent.height;
    let row = u64::from(width.div_ceil(bw)) * u64::from(block);
    let rows = u64::from(height.div_ceil(bh));
    // Both queues belong to the graphics family. Color copies use the
    // format's block size, including 12-byte RGB32. Depth/stencil uses four.
    let alignment = if convert::aspects(format) == vk::ImageAspectFlags::COLOR { u64::from(block) } else { 4 };
    // Vulkan specifies both pitches in texels, including compressed images.
    // Compute the byte footprint only to bound the actual DMA.
    if (layout.rowLength != 0 && (layout.rowLength < width || layout.rowLength % bw != 0))
        || (layout.imageHeight != 0 && (layout.imageHeight < height || layout.imageHeight % bh != 0))
    {
        return Err("Invalid image copy row layout");
    }
    let stride = if layout.rowLength == 0 { row } else { u64::from(layout.rowLength / bw) * u64::from(block) };
    let image_rows = if layout.imageHeight == 0 { rows } else { u64::from(layout.imageHeight / bh) };
    let layers = u64::from(region.image_subresource.layer_count);
    let bytes = (layers - 1).checked_mul(image_rows)
        .and_then(|v| v.checked_add(rows - 1))
        .and_then(|v| v.checked_mul(stride))
        .and_then(|v| v.checked_add(row))
        .ok_or("Image copy size overflow")?;
    if layout.offset.checked_add(bytes).is_none_or(|v| v > available) {
        return Err("Image copy exceeds buffer range");
    }
    Ok(ImageRows { row, rows, stride, image_rows, layers, alignment, bytes })
}

fn buffer_layout(
    region: &mut vk::BufferImageCopy,
    format: vk::Format,
    layout: &At1VkBufferPitch,
    available: u64,
) -> Result<u64, &'static str> {
    let rows = image_rows(region, format, layout, available)?;
    if layout.offset % rows.alignment != 0 {
        return Err("Misaligned image copy buffer offset");
    }
    if layout.rowLength != 0 && rows.stride > i32::MAX as u64 {
        return Err("Image copy row exceeds Vulkan pitch limit");
    }
    region.buffer_offset = layout.offset;
    region.buffer_row_length = layout.rowLength;
    region.buffer_image_height = layout.imageHeight;
    Ok(rows.bytes)
}

#[derive(Clone, Copy)]
enum BufferImageDirection {
    ToImage,
    ToBuffer,
}

impl BufferImageDirection {
    unsafe fn prepare<'a>(
        self,
        device: &Device,
        buffer: &'a At1VkBufferSlice,
        image: &'a At1VkImageSlice,
        extent: &At1VkImageSize,
    ) -> Result<(&'a Buffer, ImageRegion<'a>), &'static str> {
        let source = buffer.buffer.cast::<Buffer>().as_ref().ok_or("Missing buffer in image copy")?;
        let mut copy = image_region(image, extent)?;
        let (buffer_usage, image_usage) = match self {
            Self::ToImage => (At1VkBufferUsage_TransferSrc, At1VkTextureUsage_TransferDst),
            Self::ToBuffer => (At1VkBufferUsage_TransferDst, At1VkTextureUsage_TransferSrc),
        };
        if !same_device(device, &source.device) || !same_device(device, &copy.texture.device)
            || source.usage & buffer_usage == 0 || copy.texture.usage & image_usage == 0
        {
            return Err("Invalid buffer and image copy resources");
        }
        buffer_layout(&mut copy.region, copy.texture.format, &buffer.layout, source.size)?;
        Ok((source, copy))
    }

    unsafe fn record(self, state: &mut EncoderState, buffer: &Buffer, image: &ImageRegion<'_>) {
        let (buffer_access, image_access, copy) = match self {
            Self::ToImage => (copy_source(), image_destination(),
                packet::ImageCopy::ToImage(buffer.raw, image.texture.raw, image.region)),
            Self::ToBuffer => (copy_destination(), image_source(),
                packet::ImageCopy::ToBuffer(image.texture.raw, buffer.raw, image.region)),
        };
        state.use_buffer(buffer, buffer_access);
        state.use_texture(image.texture, image.range(), image_access);
        state.emit_access_barriers(AccessDomain::Explicit);
        state.copy_image(copy);
        state.end_access();
    }
}

unsafe fn encoder_image_copy(
    h: At1VkEncoder,
    buffer: *const At1VkBufferSlice,
    image: *const At1VkImageSlice,
    extent: *const At1VkImageSize,
    direction: BufferImageDirection,
) -> At1VkBool {
    if h.is_null() { return 0; }
    let encoder = ref_handle::<Encoder, _>(h);
    let Some(state) = encoder.outside_pass() else { return 0 };
    let result = (|| -> Result<(), &'static str> {
        let buffer = buffer.as_ref().ok_or("Missing image copy buffer descriptor")?;
        let image = image.as_ref().ok_or("Missing image copy texture descriptor")?;
        let extent = extent.as_ref().ok_or("Missing image copy extent")?;
        let (buffer, image) = direction.prepare(&encoder.device, buffer, image, extent)?;
        direction.record(state, buffer, &image);
        Ok(())
    })();
    if let Err(message) = result {
        state.failed = true;
        fail(&encoder.device, message);
        return 0;
    }
    1
}

#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderCopyBufferToTexture(
    h: At1VkEncoder,
    src: *const At1VkBufferSlice,
    dst: *const At1VkImageSlice,
    extent: *const At1VkImageSize,
) -> At1VkBool {
    encoder_image_copy(h, src, dst, extent, BufferImageDirection::ToImage)
}

#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderCopyTextureToBuffer(
    h: At1VkEncoder,
    src: *const At1VkImageSlice,
    dst: *const At1VkBufferSlice,
    extent: *const At1VkImageSize,
) {
    encoder_image_copy(h, dst, src, extent, BufferImageDirection::ToBuffer);
}

struct TextureCopy<'a> {
    source: ImageRegion<'a>,
    dest: ImageRegion<'a>,
    read: TextureState,
    write: TextureState,
}

impl<'a> TextureCopy<'a> {
    unsafe fn prepare(
        device: &Device,
        src: &'a At1VkImageSlice,
        dst: &'a At1VkImageSlice,
        size: &At1VkImageSize,
    ) -> Result<Self, &'static str> {
        let source = image_region(src, size)?;
        let dest = image_region(dst, size)?;
        // Different mip levels or array layers can enter transfer layouts
        // in the same native dependency. Copies within one subresource would instead need
        // GENERAL for both sides and explicit rectangle-overlap validation.
        let from = source.region.image_subresource;
        let to = dest.region.image_subresource;
        if ptr::eq(source.texture, dest.texture) && from.mip_level == to.mip_level
            && from.base_array_layer < to.base_array_layer + to.layer_count
            && to.base_array_layer < from.base_array_layer + from.layer_count
        {
            return Err("Image copy source and destination subresources overlap");
        }
        if !same_device(device, &source.texture.device)
            || !same_device(device, &dest.texture.device)
            || source.texture.format != dest.texture.format
            || from.aspect_mask != to.aspect_mask
            || source.texture.usage & At1VkTextureUsage_TransferSrc == 0
            || dest.texture.usage & At1VkTextureUsage_TransferDst == 0
        {
            return Err("Invalid image copy resources");
        }
        let mut read = image_source();
        let mut write = image_destination();
        // Both actual snapshot planes and the storage-backed live color/Z
        // images can transfer without changing their GENERAL boundary layout.
        // Ordinary uploads, clones, readbacks and swapchain images still use
        // their existing transfer layout.
        if dest.texture.boundary().layout == vk::ImageLayout::GENERAL
            && dest.texture.usage == (At1VkTextureUsage_Sampled | At1VkTextureUsage_TransferDst)
        {
            write.layout = vk::ImageLayout::GENERAL;
            if source.texture.boundary().layout == vk::ImageLayout::GENERAL {
                read.layout = vk::ImageLayout::GENERAL;
            }
        }
        Ok(Self { source, dest, read, write })
    }

    fn whole_planes(&self) -> bool {
        [&self.source, &self.dest].iter().all(|r| {
            let texture = r.texture;
            texture.mip_count == 1 && texture.layers == 1 && !texture.is_surface()
                && r.region.image_subresource.aspect_mask == convert::aspects(texture.format)
                && r.region.image_extent == texture.size
        })
    }

    unsafe fn acquire(&self, state: &mut EncoderState) {
        state.use_texture(self.source.texture, self.source.range(), self.read);
        state.use_texture(self.dest.texture, self.dest.range(), self.write);
    }

    unsafe fn record(&self, state: &mut EncoderState) {
        let copy = vk::ImageCopy::default()
            .src_subresource(self.source.region.image_subresource)
            .src_offset(self.source.region.image_offset)
            .dst_subresource(self.dest.region.image_subresource)
            .dst_offset(self.dest.region.image_offset)
            .extent(self.source.region.image_extent);
        state.copy_image(packet::ImageCopy::Image(self.source.texture.raw, self.read.layout,
            self.dest.texture.raw, self.write.layout, copy));
    }
}

// A scene snapshot can require several independently allocated planes at
// the same draw boundary. Acquire the entire group before any copy; release
// the group together, without serial barriers between independent planes.
unsafe fn copy_textures<const N: usize>(
    h: At1VkEncoder,
    src: *const [At1VkImageSlice; N],
    dst: *const [At1VkImageSlice; N],
    size: *const At1VkImageSize,
) {
    let encoder = ref_handle::<Encoder, _>(h);
    let previous = if N == 3 { encoder.state_mut().copied_planes.take() } else { None };
    let Some(state) = encoder.outside_pass() else { return };
    let (Some(src), Some(dst), Some(size)) = (src.as_ref(), dst.as_ref(), size.as_ref()) else {
        state.failed = true;
        return;
    };
    let result = (|| {
        let mut copies: [Option<TextureCopy<'_>>; N] = std::array::from_fn(|_| None);
        // Validate every member, including cross-plane aliases, before
        // acquiring any resource or changing the encoder's command stream.
        for index in 0..N {
            let copy = TextureCopy::prepare(&encoder.device, &src[index], &dst[index], size)?;
            for prior in copies[..index].iter().flatten() {
                for a in [&prior.source, &prior.dest] {
                    for b in [&copy.source, &copy.dest] {
                        if a.texture.raw == b.texture.raw {
                            return Err("Grouped texture copies require independent images");
                        }
                    }
                }
            }
            copies[index] = Some(copy);
        }
        // A retained scene can immediately restore its RGBA, R32 and D32 seed
        // into the physical attachments it just copied. Keep the seed for
        // later readers. Only the inverse full-plane transfer is redundant.
        let tuple = (N == 3 && copies.iter().flatten().all(TextureCopy::whole_planes)).then(|| [
            std::array::from_fn(|i| copies[i].as_ref().unwrap().source.texture.raw),
            std::array::from_fn(|i| copies[i].as_ref().unwrap().dest.texture.raw),
        ]);
        if let (Some([from, to]), Some([old_from, old_to])) = (tuple, previous) {
            if from == old_to && to == old_from {
                // Display-paint serials are observable even for an identical
                // write. All textures are already retained by the first copy.
                for copy in copies.iter().flatten() { state.note_texture_write(copy.dest.texture); }
                state.copied_planes = tuple;
                return Ok(());
            }
        }
        for copy in copies.iter().flatten() { copy.acquire(state); }
        state.emit_access_barriers(AccessDomain::Explicit);
        for copy in copies.iter().flatten() { copy.record(state); }
        state.copied_planes = tuple;
        state.end_access();
        Ok(())
    })();
    if let Err(message) = result {
        state.failed = true;
        fail(&encoder.device, message);
    }
}

#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderCopyTextureToTexture(
    h: At1VkEncoder,
    src: *const At1VkImageSlice,
    dst: *const At1VkImageSlice,
    size: *const At1VkImageSize,
) {
    copy_textures::<1>(h, src.cast(), dst.cast(), size);
}

#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderCopyTexturePair(
    h: At1VkEncoder,
    src: *const At1VkImageSlice,
    dst: *const At1VkImageSlice,
    size: *const At1VkImageSize,
) {
    copy_textures::<2>(h, src.cast(), dst.cast(), size);
}

#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderCopyTextureTriple(
    h: At1VkEncoder,
    src: *const At1VkImageSlice,
    dst: *const At1VkImageSlice,
    size: *const At1VkImageSize,
) {
    copy_textures::<3>(h, src.cast(), dst.cast(), size);
}
#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderReserveUpload(
    h: At1VkEncoder,
    b: At1VkBuffer,
    capacity: u64,
) -> *mut c_void {
    let encoder = ref_handle::<Encoder, _>(h);
    let Some(state) = encoder.upload_state() else { return ptr::null_mut(); };
    let buffer = clone_handle::<Buffer, _>(b);
    if !same_device(&encoder.device, &buffer.device)
        || buffer.memory != At1VkMemory_Upload || capacity == 0 || capacity > buffer.size
    {
        state.failed = true;
        fail(&encoder.device, "Upload reservation requires a native host-upload buffer");
        return ptr::null_mut();
    }
    let Some(page) = RecordedBuffer::try_upload(buffer) else { return ptr::null_mut(); };
    let pointer = page.0.mapped_ptr().unwrap().as_ptr();
    state.native.as_mut().unwrap().uploads.push(UploadLease { page, capacity, bytes: None });
    pointer.cast()
}
#[no_mangle]
pub unsafe extern "C" fn at1VkEncoderSealUpload(
    h: At1VkEncoder,
    b: At1VkBuffer,
    bytes: u64,
) -> At1VkBool {
    let encoder = ref_handle::<Encoder, _>(h);
    let Some(state) = encoder.upload_state() else { return 0; };
    let Some(upload) = state.native.as_mut().unwrap().uploads.iter_mut()
        .find(|p| Arc::as_ptr(&p.page.0) == b.cast()) else {
        fail(&encoder.device, "Upload page has no recording owner"); return 0;
    };
    if upload.bytes.is_some() || bytes > upload.capacity {
        state.failed = true;
        fail(&encoder.device, "Invalid upload publication"); return 0;
    }
    if let Err(error) = upload.page.0.flush(0, bytes) {
        driver_error(&encoder.device, error); state.failed = true; return 0;
    }
    upload.bytes = Some(bytes);
    1
}

/// The allocation owner establishes its native image layout once. Contents are
/// undefined until the engine explicitly uploads, clears or writes them.
pub(crate) unsafe fn initialize_texture(device: &Arc<Device>, texture: &Arc<Texture>) -> Result<(), String> {
    upload_stream::with_batch(device, |queue| {
        let state = queue.recording(device)?;
        let native = state.native.as_mut().unwrap();
        // An exact first upload takes this transition directly from UNDEFINED.
        native.pending_images.entry(texture.raw).or_default().push(image_barrier(
            texture, texture.range(), TextureState::NEW, texture.boundary(),
        ));
        native.keep.push(Keep::Image(texture.clone()));
        Ok(())
    })
}

impl UploadBatch {
    unsafe fn recording(&mut self, device: &Device) -> Result<&mut EncoderState, String> {
        if device.lost.load(Ordering::Acquire) {
            return Err("Cannot upload on a lost device".into());
        }
        if self.pending.is_none() {
            // Independent resource receipts retain CPU commands until their
            // first submitted reader. They share one native upload list at
            // that boundary instead of allocating a command pool per image.
            self.pending = Some(new_recording(device, self.append_sealed_pages)
                .map_err(|e| format!("Create upload commands: {e}"))?);
        }
        Ok(self.pending.as_mut().unwrap())
    }

    unsafe fn stage_data(&mut self, device: &Arc<Device>, src: *const u8, bytes: usize,
                         alignment: u64) -> Result<(vk::Buffer, u64), String> {
        self.stage_with(device, bytes as u64, alignment, |dst| ptr::copy_nonoverlapping(src, dst, bytes))
    }

    unsafe fn stage_with(&mut self, device: &Arc<Device>, bytes: u64, alignment: u64,
                         write: impl FnOnce(*mut u8)) -> Result<(vk::Buffer, u64), String> {
        let (page, offset) = self.stage(device, bytes, alignment)?;
        write(page.mapped_ptr().unwrap().as_ptr().add(offset as usize));
        page.flush(offset, bytes).map_err(|e| format!("Flush staging upload: {e}"))?;
        Ok((page.raw, offset))
    }

    unsafe fn stage(
        &mut self,
        device: &Arc<Device>,
        bytes: u64,
        alignment: u64,
    ) -> Result<(&Buffer, u64), String> {
        if device.lost.load(Ordering::Acquire) { return Err("Cannot stage an upload on a lost device".into()); }
        for index in 0..self.active_pages {
            let page = &self.pages[index];
            let offset = page.cursor.next_multiple_of(alignment);
            if let Some(end) = offset.checked_add(bytes).filter(|&end| end <= page.buffer.size) {
                let page = &mut self.pages[index];
                page.cursor = end;
                return Ok((&page.buffer, offset));
            }
        }

        // Reclaim from the beginning only after every older packet retires.
        // An immutable capture stream can supply an untouched tail to a later
        // cut. Keep those owners in separate noncoherent atoms, so flushing
        // new bytes never overlaps an older packet's GPU reads.
        let idle = self.pages[self.active_pages..].iter_mut().position(|page|
            bytes <= page.buffer.size && Arc::get_mut(&mut page.buffer).is_some());
        let atom = device.adapter.properties.limits.non_coherent_atom_size.max(1);
        let tail = || self.append_sealed_pages.then(|| self.pages[self.active_pages..].iter().enumerate().find_map(|(relative, page)| {
            let offset = page.cursor.next_multiple_of(atom).next_multiple_of(alignment);
            offset.checked_add(bytes).filter(|&end| end <= page.buffer.size)
                .map(|_| (self.active_pages + relative, offset))
        })).flatten();
        let (index, offset) = match idle.map(|relative| (self.active_pages + relative, 0)).or_else(tail) {
            Some(found) => found,
            None => {
                let capacity = bytes.max(1024 * 1024).checked_next_power_of_two()
                    .ok_or("Upload page size overflow")?;
                let buffer = resources::create_buffer_named(device.clone(), capacity,
                    At1VkBufferUsage_TransferSrc, At1VkMemory_Upload, "native transfer upload")?;
                self.pages.push(UploadPage { buffer, cursor: 0 });
                (self.pages.len() - 1, 0)
            }
        };
        self.recording(device)?;
        self.pages.swap(self.active_pages, index);
        let page = &mut self.pages[self.active_pages];
        self.pending.as_mut().unwrap().keep(Keep::Upload(page.buffer.clone()));
        self.active_pages += 1;
        page.cursor = offset + bytes;
        Ok((&page.buffer, offset))
    }
}
pub(super) unsafe fn record_buffer_upload(
    queue: &mut UploadBatch,
    device: &Arc<Device>,
    buffer: &Buffer,
    offset: u64,
    data: &[u8],
) -> Result<(), String> {
    if data.is_empty() {
        return Ok(());
    }
    let (source_buffer, source) = queue.stage_data(device, data.as_ptr(), data.len(), 1)?;
    // Host writes finish before vkQueueSubmit2. Upload pages retire before reuse.
    let state = queue.pending.as_mut().unwrap();
    state.use_buffer(buffer, copy_destination());
    state.emit_access_barriers(AccessDomain::Explicit);
    state.emit(Command::UploadBuffer(source_buffer, buffer.raw, vk::BufferCopy {
        src_offset: source,
        dst_offset: offset,
        size: data.len() as u64,
    }));
    state.end_access();
    Ok(())
}

// Validate before taking the upload lock. Report errors only after the
// batch has been released, since device callbacks can submit more work.
unsafe fn upload(
    q: At1VkDevice,
    write: impl FnOnce(&Arc<Device>) -> Result<(), String>,
) -> At1VkBool {
    if q.is_null() { return 0; }
    let device = clone_handle::<Device, _>(q);
    match write(&device) {
        Ok(()) => 1,
        Err(message) => {
            fail(&device, message);
            0
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn at1VkUploadBuffer(
    q: At1VkDevice,
    b: At1VkBuffer,
    offset: u64,
    data: *const c_void,
    size: usize,
) -> At1VkBool {
    upload(q, |device| {
        let buffer = b.cast::<Buffer>().as_ref().ok_or("Missing queued buffer")?;
        if !same_device(device, &buffer.device)
            || !bounds(buffer, offset, size as u64)
            || size > isize::MAX as usize || (size != 0 && data.is_null())
            || buffer.usage & At1VkBufferUsage_TransferDst == 0
        {
            return Err("Invalid queued buffer write".into());
        }
        upload_stream::with_batch(device, |batch| {
            record_buffer_upload(batch, device, buffer, offset, slice(data.cast(), size))
        })
    })
}

#[no_mangle]
pub unsafe extern "C" fn at1VkUploadTexture(
    q: At1VkDevice,
    dst: *const At1VkImageSlice,
    data: *const c_void,
    data_size: usize,
    layout: *const At1VkBufferPitch,
    size: *const At1VkImageSize,
) -> At1VkBool {
    upload(q, |device| {
        let (Some(dst), Some(layout), Some(size)) = (dst.as_ref(), layout.as_ref(), size.as_ref())
        else {
            return Err("Missing queued texture descriptor".into());
        };
        let mut image = image_region(dst, size)?;
        if !same_device(device, &image.texture.device)
            || image.texture.usage & At1VkTextureUsage_TransferDst == 0
            || data.is_null() || data_size > isize::MAX as usize
        {
            return Err("Invalid queued image write".into());
        }
        // The host prefix is skipped before staging. Only the staging offset
        // is used by Vulkan, so an asset can start at any byte in its file.
        let rows = image_rows(&image.region, image.texture.format, layout, data_size as u64)?;
        let pixels = data.cast::<u8>().add(layout.offset as usize);
        upload_stream::with_batch(device, |batch| {
            let (source, offset) = rows.stage(batch, device, pixels)?;
            image.region.buffer_offset = offset;
            let state = batch.pending.as_mut().unwrap();
            // The staging writes precede submission. Only the image needs barriers.
            state.use_texture(image.texture, image.range(), image_destination());
            state.emit_access_barriers(AccessDomain::Explicit);
            state.upload_image(source, image.texture.raw, std::slice::from_ref(&image.region), "upload-image");
            state.end_access();
            Ok(())
        })
    })
}

#[no_mangle]
pub unsafe extern "C" fn at1VkUploadTextureFromBuffer(
    q: At1VkDevice,
    dst: *const At1VkImageSlice,
    src: At1VkBuffer,
    layout: *const At1VkBufferPitch,
    extent: *const At1VkImageSize,
) -> At1VkBool {
    upload(q, |device| {
        let (Some(dst), Some(layout), Some(extent)) = (dst.as_ref(), layout.as_ref(), extent.as_ref()) else {
            return Err("Missing queued buffer-to-image descriptor".into());
        };
        let source = At1VkBufferSlice { buffer: src, layout: *layout };
        let direction = BufferImageDirection::ToImage;
        let (buffer, region) = direction.prepare(device, &source, dst, extent)?;
        upload_stream::with_batch(device, |batch| {
            direction.record(batch.recording(device)?, buffer, &region);
            Ok(())
        })
    })
}

#[no_mangle]
pub unsafe extern "C" fn at1VkUploadRgba8MipChain(
    q: At1VkDevice,
    t: At1VkTexture,
    count: u32,
    mips: *const At1VkRgba8MipData,
) -> At1VkBool {
    upload(q, |device| {
        let texture = t.cast::<Texture>().as_ref().ok_or("Missing RGBA8 mip texture")?;
        if !same_device(device, &texture.device)
            || texture.layers != 1
            || texture.format != vk::Format::R8G8B8A8_UNORM
            || texture.usage & At1VkTextureUsage_TransferDst == 0
            || count != texture.mip_count
            || mips.is_null()
        {
            return Err("Invalid RGBA8 mip chain".into());
        }
        let mips = slice(mips, count as usize);
        // Validate every level before recording any write.
        for (level, mip) in mips.iter().enumerate() {
            let words = u64::from((texture.size.width >> level).max(1))
                * u64::from((texture.size.height >> level).max(1));
            if mip.pixels.is_null() || mip.wordCount as u64 != words {
                return Err("Invalid RGBA8 mip extent".into());
            }
        }
        upload_stream::with_batch(device, |batch| record_mip_chain(batch, device, texture, mips))
    })
}

unsafe fn record_mip_chain(
    queue: &mut UploadBatch,
    device: &Arc<Device>,
    texture: &Texture,
    mips: &[At1VkRgba8MipData],
) -> Result<(), String> {
    // A 2D image with u32 dimensions has at most 32 mip levels. Keep the
    // normal staging page sizes even when a chain crosses page boundaries.
    let mut regions = [vk::BufferImageCopy::default(); u32::BITS as usize];
    let mut buffers = [vk::Buffer::null(); u32::BITS as usize];
    for (level, mip) in mips.iter().enumerate() {
        let bytes = mip.wordCount.checked_mul(4).ok_or("Mip upload size overflow")?;
        let (buffer, offset) = queue.stage_data(device, mip.pixels.cast(), bytes, 4)?;
        buffers[level] = buffer;
        regions[level] = vk::BufferImageCopy::default().buffer_offset(offset)
            .image_subresource(vk::ImageSubresourceLayers::default()
                .aspect_mask(vk::ImageAspectFlags::COLOR).mip_level(level as u32).layer_count(1))
            .image_extent(vk::Extent3D {
                width: (texture.size.width >> level).max(1),
                height: (texture.size.height >> level).max(1),
                depth: 1,
            });
    }

    let state = queue.pending.as_mut().unwrap();
    state.use_texture(texture, texture.range(), image_destination());
    state.emit_access_barriers(AccessDomain::Explicit);
    let mut first = 0;
    for group in buffers[..mips.len()].chunk_by(|a, b| a == b) {
        let end = first + group.len();
        state.upload_image(group[0], texture.raw, &regions[first..end], "upload-mips");
        first = end;
    }
    state.end_access();
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn transfer_offsets_follow_format_and_range() {
        let mut region = vk::BufferImageCopy {
            image_subresource: vk::ImageSubresourceLayers::default().layer_count(1),
            image_extent: vk::Extent3D { width: 3, height: 1, depth: 1 },
            ..Default::default()
        };
        for (format, alignment, bytes) in [
            (vk::Format::R8_UNORM, 1, 3),
            (vk::Format::R16_UINT, 2, 6),
            (vk::Format::D16_UNORM, 4, 6),
            (vk::Format::R32G32B32_SFLOAT, 12, 36),
        ] {
            region.image_subresource.aspect_mask = convert::aspects(format);
            let mut pitch = At1VkBufferPitch { offset: alignment, ..Default::default() };
            assert_eq!(buffer_layout(&mut region, format, &pitch, alignment + bytes), Ok(bytes));
            assert!(buffer_layout(&mut region, format, &pitch, alignment + bytes - 1).is_err());
            if alignment > 1 {
                pitch.offset -= 1;
                assert!(buffer_layout(&mut region, format, &pitch, alignment + bytes).is_err());
            }
        }
        let pitch = At1VkBufferPitch { rowLength: 1 << 29, ..Default::default() };
        assert!(buffer_layout(&mut region, vk::Format::R32_UINT, &pitch, 12).is_err());
    }

    #[test]
    fn copy_pitch_uses_texels_even_for_compressed_array_layers() {
        let mut region = vk::BufferImageCopy {
            image_subresource: vk::ImageSubresourceLayers::default().layer_count(2),
            image_extent: vk::Extent3D { width: 7, height: 5, depth: 1 },
            ..Default::default()
        };
        let format = vk::Format::BC1_RGBA_UNORM_BLOCK;
        let mut pitch = At1VkBufferPitch { offset: 8, rowLength: 12, imageHeight: 12 };
        // One 3x3 block plane, one padded row, then two blocks in the last row.
        assert_eq!(buffer_layout(&mut region, format, &pitch, 120), Ok(112));
        assert_eq!((region.buffer_offset, region.buffer_row_length, region.buffer_image_height), (8, 12, 12));
        assert!(buffer_layout(&mut region, format, &pitch, 119).is_err());
        pitch.offset = 1;
        assert!(buffer_layout(&mut region, format, &pitch, 120).is_err());
        pitch.offset = 8;
        pitch.rowLength = 10;
        assert!(buffer_layout(&mut region, format, &pitch, 120).is_err());
        pitch.rowLength = 0;
        pitch.imageHeight = 5;
        assert!(buffer_layout(&mut region, format, &pitch, 120).is_err());
        pitch.imageHeight = 0;
        assert_eq!(buffer_layout(&mut region, format, &pitch, 72), Ok(64));
        assert_eq!((region.buffer_row_length, region.buffer_image_height), (0, 0));
    }

    #[test]
    #[ignore = "requires a Vulkan 1.3+ device"]
    fn small_sampled_images_bound_allocator_growth() {
        unsafe {
            let handle = test_api::device(ptr::null());
            let device = ref_handle::<Device, _>(handle);
            let desc = At1VkTextureDescriptor {
                size: At1VkImageSize { width: 512, height: 512, layers: 1 },
                mipLevelCount: 1, format: At1VkTextureFormat_RGBA8Unorm,
                usage: At1VkTextureUsage_Sampled | At1VkTextureUsage_TransferDst,
                ..Default::default()
            };
            // Keep enough images live to cross the first 32 MiB pool. Live
            // image bytes alone cannot reveal an oversized backing block.
            let mut held = Vec::new();
            let mut previous = device.image_allocator.lock().capacity();
            let mut growth = Vec::new();
            let mut dedicated = 0;
            for n in 1..=40 {
                let texture = at1VkDeviceCreateTexture(handle, &desc);
                assert!(!texture.is_null(), "failed to create image {n}");
                held.push(texture);
                let image = ref_handle::<Texture, _>(texture);
                let req = device.raw.get_image_memory_requirements(image.raw);
                if let TextureStorage::Owned(Some(allocation)) = &image.storage {
                    dedicated += u32::from(allocation.is_dedicated());
                }
                let capacity = device.image_allocator.lock().capacity();
                if capacity > previous {
                    growth.push((n, capacity - previous, req.size.next_multiple_of(req.alignment)));
                }
                previous = capacity;
            }
            for texture in held { at1VkTextureRelease(texture); }
            at1VkDeviceRelease(handle);

            eprintln!("dedicated images {dedicated}/40, pool growth (image, bytes, aligned requirement): {growth:?}");
            assert!(!growth.is_empty(), "expected at least one backing allocation");
            assert!(growth.iter().all(|&(_, bytes, required)| bytes <= required.max(16 * 1024 * 1024)),
                    "oversized image allocation: {growth:?}");
        }
    }

    #[test]
    #[ignore = "requires a Vulkan 1.3+ device"]
    fn invalid_buffer_transfers_fail_the_encoder() {
        unsafe {
            let device = test_api::device(ptr::null());
            let buffer = At1VkBufferSlice::default();
            let image = At1VkImageSlice::default();
            let extent = At1VkImageSize { width: 1, height: 1, layers: 1 };
            let run = |operation: &dyn Fn(At1VkEncoder)| {
                let encoder = at1VkBeginEncoding(device);
                assert!(!encoder.is_null());
                operation(encoder);
                assert!(at1VkEncoderFinish(encoder).is_null());
                at1VkEncoderRelease(encoder);
            };
            run(&|encoder| at1VkEncoderCopyTextureToBuffer(encoder, &image, &buffer, &extent));
            run(&|encoder| assert_eq!(at1VkEncoderCopyBufferToTexture(encoder, &buffer, &image, &extent), 0));
            run(&|encoder| at1VkEncoderClearBuffer(encoder, ptr::null_mut(), 0, 4));
            run(&|encoder| at1VkEncoderCopyBufferToBuffer(encoder, ptr::null_mut(), 0, ptr::null_mut(), 0, 4));
            let data = resources::at1VkDeviceCreateBuffer(device, &At1VkBufferDescriptor {
                size: 11,
                usage: At1VkBufferUsage_TransferSrc | At1VkBufferUsage_TransferDst,
                ..Default::default()
            });
            assert!(!data.is_null());
            run(&|encoder| at1VkEncoderCopyBufferToBuffer(encoder, data, 1, data, 3, 3));
            run(&|encoder| at1VkEncoderCopyBufferToBuffer(encoder, data, 0, data, 9, 3));
            run(&|encoder| at1VkEncoderClearBuffer(encoder, data, 1, 4));
            resources::at1VkBufferRelease(data);
            at1VkDeviceRelease(device);
        }
    }
}
