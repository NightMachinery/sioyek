#include "pdf_renderer.h"
#include "render_cache_policy.h"
#include "utils.h"
#include <qdatetime.h>
#include <QOpenGLContext>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <atomic>
#include <chrono>
#ifdef __APPLE__
#include <dispatch/dispatch.h>
#include <malloc/malloc.h>
#endif

extern bool LINEAR_TEXTURE_FILTERING;
extern int NUM_V_SLICES;
extern int NUM_H_SLICES;
extern bool TOUCH_MODE;
//extern bool AUTO_EMBED_ANNOTATIONS;
extern bool CASE_SENSITIVE_SEARCH;
extern bool SMARTCASE_SEARCH;
extern float GAMMA;
extern float DARK_MODE_CONTRAST;
extern float CUSTOM_BACKGROUND_COLOR[3];
extern float CUSTOM_TEXT_COLOR[3];
extern float CUSTOM_COLOR_CONTRAST;
extern int MAX_PENDING_REQUESTS;
extern int RENDER_CACHE_SIZE_MB;
extern unsigned int CACHE_INVALID_MILIES;

#ifdef __APPLE__
namespace {
// The dispatch source has process lifetime and never references a renderer.
std::atomic<bool> memory_pressure_pending{false};
void on_memory_pressure(void*) {
    memory_pressure_pending.store(true, std::memory_order_relaxed);
}
void release_unused_heap() {
    dispatch_async_f(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW, 0), nullptr,
        [](void*) { malloc_zone_pressure_relief(nullptr, 0); });
}
void install_memory_pressure_source() {
    static std::once_flag once;
    std::call_once(once, [] {
        dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
            DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL,
            dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0));
        if (source) {
            dispatch_source_set_event_handler_f(source, on_memory_pressure);
            dispatch_resume(source);
        }
    });
}
}
#endif

PdfRenderer::PdfRenderer(int num_threads, bool* should_quit_pointer, fz_context* context_to_clone) : context_to_clone(context_to_clone),
pixmaps_to_drop(num_threads),
pixmap_drop_mutex(num_threads),
thread_rendering_mutex(num_threads),
thread_contexts(num_threads),
should_quit_pointer(should_quit_pointer),
num_threads(num_threads)
{

#ifdef __APPLE__
    install_memory_pressure_source();
    // Returning large freed allocations does not invalidate cached textures.
    // Wait for a quiet interval so the allocator can reuse them during zoom.
    auto* idle_heap_timer = new QTimer(this);
    idle_heap_timer->setSingleShot(true);
    connect(this, &PdfRenderer::render_advance, this, [idle_heap_timer] {
        idle_heap_timer->start(10000);
    });
    connect(idle_heap_timer, &QTimer::timeout, this, release_unused_heap);
#endif
    // this interval must be less than cache invalidation time
    garbage_collect_timer.setInterval(1000);
    garbage_collect_timer.start();

    for (int i = 0; i < num_threads; i++) {
        thread_busy_status.push_back(false);
    }
    QObject::connect(&garbage_collect_timer, &QTimer::timeout, [&]() {
        delete_old_pages();
        collect_memory();
        });
}

fz_context* PdfRenderer::init_context() {
    return fz_clone_context(context_to_clone);
}


void PdfRenderer::start_threads() {

    for (int i = 0; i < num_threads; i++) {
        worker_threads.push_back(std::thread([&, i]() {
            run(i);
            }));
    }
    search_thread = std::thread([&]() {
        run_search(num_threads);
        });
}

void PdfRenderer::join_threads()
{
    for (auto& worker : worker_threads) {
        worker.join();
    }
    search_thread.join();
}


void PdfRenderer::add_request(std::wstring document_path, int page, bool should_render_annotations, float zoom_level, float display_scale, int index, int num_h_slices, int num_v_slices) {
    //fz_document* doc = get_document_with_path(document_path);
    if (document_path.size() > 0) {
        RenderRequest req;
        req.path = document_path;
        req.page = page;
        req.zoom_level = zoom_level;
        req.slice_index = index;
        req.num_h_slices = num_h_slices;
        req.num_v_slices = num_v_slices;
        req.display_scale = display_scale;
        req.should_render_annotations = should_render_annotations;

        pending_requests_mutex.lock();
        // if the zoom level has changed, there is no point in previous requests with a different zoom level
        for (int i = pending_render_requests.size() - 1; i >= 0; i--) {
            if (pending_render_requests[i].path == req.path && pending_render_requests[i].page == req.page && (pending_render_requests[i].zoom_level != zoom_level)) {
                pending_render_requests.erase(pending_render_requests.begin() + i);
            }
        }
        bool should_add = true;
        for (size_t i = 0; i < pending_render_requests.size(); i++) {
            if (pending_render_requests[i] == req) {
                should_add = false;
            }
        }
        if (should_add) {
            pending_render_requests.push_back(req);
        }
        if (pending_render_requests.size() > (size_t) MAX_PENDING_REQUESTS) {
            pending_render_requests.erase(pending_render_requests.begin());
        }
        pending_requests_mutex.unlock();
        if (should_add) render_requested.notify_one();
    }
    else {
        std::wcout << "Error: could not find documnet" << std::endl;
    }
}
void PdfRenderer::add_request(std::wstring document_path,
    int page,
    std::wstring term,
    bool is_regex,
    std::vector<SearchResult>* out,
    float* percent_done,
    bool* is_searching,
    std::mutex* mut,
    std::optional<std::pair<int, int>> range) {

    //fz_document* doc = get_document_with_path(document_path);
    if (document_path.size() > 0) {

        SearchRequest req;
        req.path = document_path;
        req.start_page = page;
        req.search_term = term;
        req.search_results_mutex = mut;
        req.search_results = out;
        req.percent_done = percent_done;
        req.is_searching = is_searching;
        req.range = range;
        req.is_regex = is_regex;

        search_request_mutex.lock();
        pending_search_request = req;
        search_request_mutex.unlock();
    }
    else {
        std::wcout << "Error: could not find document" << std::endl;
    }
}

//should only be called from the main thread

GLuint PdfRenderer::find_rendered_page(std::wstring path, int page, bool should_render_annotations, int index, int num_h_slices, int num_v_slices, float zoom_level, float display_scale, int* page_width, int* page_height) {
    //fz_document* doc = get_document_with_path(path);
    if (path.size() > 0) {
        RenderRequest req;
        req.path = path;
        req.page = page;
        req.zoom_level = zoom_level;
        req.slice_index = index;
        req.num_h_slices = num_h_slices;
        req.num_v_slices = num_v_slices;
        req.display_scale = display_scale;
        req.should_render_annotations = should_render_annotations;
        cached_response_mutex.lock();
        GLuint result = 0;
        for (auto& cached_resp : cached_responses) {
            if (cached_resp.pending) continue;

            if ((cached_resp.request == req) && (cached_resp.invalid == false)) {
                cached_resp.last_access_time = QDateTime::currentMSecsSinceEpoch();

                if (page_width) *page_width = cached_resp.width;
                if (page_height) *page_height = cached_resp.height;

                // We can only use OpenGL in the main thread, so we can not upload the rendered
                // pixmap into a texture in the worker thread, so whenever we get a rendered page
                // in the main thread, we initialize its OpenGL texture if it is not initialized already
                if (cached_resp.texture != 0) {
                    result = cached_resp.texture;
                }
                else {
                    glGenTextures(1, &result);
                    glBindTexture(GL_TEXTURE_2D, result);

                    if (LINEAR_TEXTURE_FILTERING) {
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    }
                    else {
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    }

#ifdef GL_CLAMP
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
#else
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
#endif


                    // OpenGL usually expects powers of two textures and since our pixmaps dimensions are
                    // often not powers of two, we set the unpack alignment to 1 (no alignment) 

                    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, cached_resp.pixmap->w, cached_resp.pixmap->h, 0, GL_RGB, GL_UNSIGNED_BYTE, cached_resp.pixmap->samples);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

                    // don't need the pixmap anymore
                    pixmap_drop_mutex[cached_resp.thread].lock();
                    pixmaps_to_drop[cached_resp.thread].push_back(cached_resp.pixmap);
                    cached_resp.texture = result;
                    pixmap_drop_mutex[cached_resp.thread].unlock();

                }
                break;
            }
        }
        cached_response_mutex.unlock();
        if (result == 0) {
            if (TOUCH_MODE) {
                if (!no_rerender) {
                    add_request(path, page, should_render_annotations, zoom_level, display_scale, index, num_h_slices, num_v_slices);
                }
            }
            else {
                add_request(path, page, should_render_annotations, zoom_level, display_scale, index, num_h_slices, num_v_slices);
            }
            return try_closest_rendered_page(
                path,
                page,
                should_render_annotations,
                index,
                num_h_slices,
                num_v_slices,
                zoom_level,
                display_scale,
                page_width,
                page_height
            );
        }
        return result;
    }
    return 0;
}

bool PdfRenderer::has_reusable_rendered_page(const RenderRequest& request) {
    std::lock_guard<std::mutex> lock(cached_response_mutex);
    for (const auto& response : cached_responses) {
        const auto& candidate = response.request;
        if (response.pending || response.invalid || candidate.path != request.path ||
            candidate.page != request.page || candidate.should_render_annotations != request.should_render_annotations ||
            candidate.display_scale != request.display_scale || candidate.slice_index != request.slice_index ||
            candidate.num_h_slices != request.num_h_slices || candidate.num_v_slices != request.num_v_slices) continue;
        // Exact pixmaps can be uploaded by find_rendered_page; a different zoom must already have a texture.
        if (response.texture || (candidate.zoom_level == request.zoom_level && response.pixmap)) return true;
    }
    return false;
}

std::optional<RenderRequest> PdfRenderer::find_fallback_grid(const RenderRequest& request) {
    std::lock_guard<std::mutex> lock(cached_response_mutex);
    std::optional<RenderRequest> best;
    double best_distance = 0;
    for (const auto& response : cached_responses) {
        const auto& candidate = response.request;
        if (response.pending || response.invalid || !response.texture ||
            candidate.path != request.path || candidate.page != request.page ||
            candidate.should_render_annotations != request.should_render_annotations ||
            candidate.display_scale != request.display_scale || candidate.zoom_level <= 0 ||
            (candidate.zoom_level == request.zoom_level && candidate.num_h_slices == request.num_h_slices &&
             candidate.num_v_slices == request.num_v_slices &&
             (candidate.slice_index < 0) == (request.slice_index < 0))) continue;
        double distance = std::abs(std::log(candidate.zoom_level / request.zoom_level));
        // A whole page provides coverage even when an older tiled grid is incomplete.
        bool whole = candidate.slice_index < 0;
        bool best_whole = best && best->slice_index < 0;
        if (!best || (whole && !best_whole) || (whole == best_whole && distance < best_distance)) {
            best = candidate;
            best_distance = distance;
        }
    }
    return best;
}

GLuint PdfRenderer::find_cached_fallback(const RenderRequest& request, float display_zoom, int* width, int* height) {
    std::lock_guard<std::mutex> lock(cached_response_mutex);
    for (auto& response : cached_responses) {
        if (!response.pending && !response.invalid && response.texture && response.request == request) {
            response.last_access_time = QDateTime::currentMSecsSinceEpoch();
            if (width) *width = static_cast<int>(response.width * display_zoom / request.zoom_level);
            if (height) *height = static_cast<int>(response.height * display_zoom / request.zoom_level);
            return response.texture;
        }
    }
    return 0;
}

GLuint PdfRenderer::try_closest_rendered_page(std::wstring doc_path, int page, bool should_render_annotations, int index, int num_h_slices, int num_v_slices, float zoom_level, float display_scale, int* page_width, int* page_height) {
    /*
    If the requested page is not available, we try to find the rendered page with the closest
    possible zoom level to our request and return that instead
    */
    cached_response_mutex.lock();

    float min_diff = 10000.0f;
    GLuint best_texture = 0;

    RenderResponse* best_response = nullptr;
    for (auto& cached_resp : cached_responses) {
        if (cached_resp.pending || cached_resp.invalid) continue;
        if ((cached_resp.request.slice_index == index) &&
            (cached_resp.request.num_h_slices == num_h_slices) &&
            (cached_resp.request.num_v_slices == num_v_slices) &&
            (cached_resp.request.path == doc_path) &&
            (cached_resp.request.display_scale == display_scale) &&
            (cached_resp.request.should_render_annotations == should_render_annotations) &&
            (cached_resp.request.page == page) &&
            (cached_resp.texture != 0)) {
            float diff = std::abs(cached_resp.request.zoom_level - zoom_level);
            if (diff <= min_diff) {
                min_diff = diff;
                best_texture = cached_resp.texture;
                best_response = &cached_resp;
                if (page_width) *page_width = static_cast<int>(cached_resp.width * zoom_level / cached_resp.request.zoom_level);
                if (page_height) *page_height = static_cast<int>(cached_resp.height * zoom_level / cached_resp.request.zoom_level);
            }
        }
    }
    if (best_response) best_response->last_access_time = QDateTime::currentMSecsSinceEpoch();
    cached_response_mutex.unlock();
    return best_texture;
}

void PdfRenderer::delete_old_pages(bool force_all, bool invalidate_all) {
    /*
    Deletes old cached pages. This function should only be called from the main thread.
    OpenGL textures require a current shared context. Pixmaps are freed on the thread
    that created them, so we add old pixmaps to pixmaps_to_delete and delete them later from the worker thread
    */

    if (no_rerender) {
        // don't release while resizing, can cause a blank screen
        return;
    }

    cached_response_mutex.lock();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const size_t page_limit = static_cast<size_t>(std::max(0, num_cached_pages + extra_cached_pages))
        * static_cast<size_t>(std::max(1, NUM_V_SLICES)) * static_cast<size_t>(std::max(1, NUM_H_SLICES));
    // This is a soft budget. Recently used slices and in-flight renders stay alive,
    // even if the visible working set alone exceeds the budget. RGB textures may
    // occupy four bytes per pixel in the driver; use that conservative estimate.
    const uint64_t byte_limit = uint64_t(std::max(1, RENDER_CACHE_SIZE_MB)) * 1024 * 1024;
    auto response_bytes = [](const RenderResponse& resp) -> uint64_t {
        if (resp.pending || resp.width <= 0 || resp.height <= 0) return 0;
        if (resp.texture) return uint64_t(resp.width) * uint64_t(resp.height) * 4;
        if (resp.pixmap) return uint64_t(resp.pixmap->stride) * uint64_t(resp.pixmap->h);
        return 0;
    };
    std::vector<RenderCacheEntry> entries;
    entries.reserve(cached_responses.size());
    for (auto& response : cached_responses) {
        if (invalidate_all) response.invalid = true;
        entries.push_back({response.last_access_time, response_bytes(response), response.pending,
                           response.request.slice_index >= 0});
    }
    if (invalidate_all || force_all) document_invalidation_generation.fetch_add(1, std::memory_order_relaxed);
    auto selected = select_render_cache_evictions(entries, now, CACHE_INVALID_MILIES,
        page_limit, byte_limit, force_all);
    for (size_t index : selected) {
        RenderResponse resp = cached_responses[index];
        if (resp.texture) {
            textures_to_delete.push_back(resp.texture);
        } else if (resp.pixmap) {
            std::lock_guard<std::mutex> lock(pixmap_drop_mutex[resp.thread]);
            pixmaps_to_drop[resp.thread].push_back(resp.pixmap);
        }
        cached_responses.erase(cached_responses.begin() + index);
    }
    cached_response_mutex.unlock();
}

void PdfRenderer::delete_queued_textures() {
    // Called by paintGL, where Qt has made a context in the shared group current.
    if (!QOpenGLContext::currentContext() || textures_to_delete.empty()) return;
    glDeleteTextures(static_cast<GLsizei>(textures_to_delete.size()), textures_to_delete.data());
    textures_to_delete.clear();
}

void PdfRenderer::register_reader_widget(QOpenGLWidget* widget) {
    reader_widgets.push_back(widget);
}

void PdfRenderer::trim_render_cache(bool hidden) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    std::lock_guard<std::mutex> cache_lock(cached_response_mutex);
    for (size_t i = cached_responses.size(); i-- > 0;) {
        const RenderResponse& resp = cached_responses[i];
        if (resp.pending || (!hidden && now - resp.last_access_time <= CACHE_INVALID_MILIES)) continue;
        if (resp.texture) {
            textures_to_delete.push_back(resp.texture);
        } else if (resp.pixmap) {
            std::lock_guard<std::mutex> drop_lock(pixmap_drop_mutex[resp.thread]);
            pixmaps_to_drop[resp.thread].push_back(resp.pixmap);
        }
        cached_responses.erase(cached_responses.begin() + i);
    }
}

void PdfRenderer::collect_memory() {
    // Registration happens at widget construction, including widgets not painted yet.
    // A visible reader in any window keeps the application out of hidden mode.
    bool has_reader = false;
    bool any_visible = false;
    QOpenGLWidget* context_widget = nullptr;
    for (auto it = reader_widgets.begin(); it != reader_widgets.end();) {
        if (!*it) { it = reader_widgets.erase(it); continue; }
        QOpenGLWidget* widget = it->data();
        has_reader = true;
        if (widget->isVisible() && !widget->window()->isMinimized()) any_visible = true;
        if (widget->isValid()) context_widget = widget;
        ++it;
    }
    bool hidden = false;
    if (has_reader && !any_visible) {
        if (!hidden_timer.isValid()) hidden_timer.start();
        hidden = hidden_timer.elapsed() >= 10000;
    } else {
        hidden_timer.invalidate();
        hidden_store_trimmed = false;
    }
    bool pressure = false;
#ifdef __APPLE__
    pressure = memory_pressure_pending.exchange(false, std::memory_order_relaxed);
#endif
    if (!hidden && !pressure && textures_to_delete.empty()) return;
    if (hidden) {
        std::lock_guard<std::mutex> lock(pending_requests_mutex);
        pending_render_requests.clear();
    }
    if (hidden || pressure) trim_render_cache(hidden);
    if (pressure || (hidden && !hidden_store_trimmed)) {
        document_invalidation_generation.fetch_add(1, std::memory_order_relaxed);
        // Cloned contexts share a store protected by MuPDF's allocation lock.
        fz_empty_store(context_to_clone);
#ifdef __APPLE__
        // Workers drain queued pixmaps asynchronously. Give them a chance to
        // finish before asking malloc to return unused pages, off the UI thread.
        QTimer::singleShot(1000, this, release_unused_heap);
#endif
        if (hidden) hidden_store_trimmed = true;
    }
    if (context_widget && !textures_to_delete.empty()) {
        // Do not replace a context owned by an outer Qt paint or nested event loop.
        QOpenGLContext* current = QOpenGLContext::currentContext();
        if (current) {
            if (QOpenGLContext::areSharing(current, context_widget->context())) delete_queued_textures();
        } else {
            context_widget->makeCurrent();
            if (QOpenGLContext::currentContext() == context_widget->context()) {
                delete_queued_textures();
                context_widget->doneCurrent();
            }
        }
    }
}

void PdfRenderer::run_search(int thread_index)
{
    fz_context* mupdf_context = init_context();
    std::uint64_t seen_generation = 0;

    while (!(*should_quit_pointer)) {
        refresh_worker_documents(thread_index, mupdf_context, seen_generation);
        // Publish the active path while removing the pending request, so a
        // cleanup cannot miss a search between dequeue and execution.
        search_request_mutex.lock();
        if (pending_search_request.has_value()) {
            SearchRequest req = pending_search_request.value();
            pending_search_request = {};
            search_is_busy = true;
            active_search_path = req.path;
            active_search_flag = req.is_searching;
            cancel_active_search = false;
            search_request_mutex.unlock();

            SearchCaseSensitivity search_case_sensitivity = SearchCaseSensitivity::CaseInsensitive;
            if (CASE_SENSITIVE_SEARCH) search_case_sensitivity = SearchCaseSensitivity::CaseSensitive;
            if (SMARTCASE_SEARCH) search_case_sensitivity = SearchCaseSensitivity::SmartCase;

            fz_document* doc = get_document_with_path(thread_index, mupdf_context, req.path);

            int num_pages_in_document = fz_count_pages(mupdf_context, doc);

            int page_begin = 0;
            int page_end = num_pages_in_document - 1;

            if (req.range) {
                page_begin = req.range.value().first - 1;
                page_end = req.range.value().second - 1;
            }
            // make sure page range is valid {
            if (page_begin < 0) page_begin = 0;
            if (page_begin > num_pages_in_document - 1) page_begin = num_pages_in_document - 1;
            if (page_end < 0) page_end = 0;
            if (page_end > num_pages_in_document - 1) page_end = num_pages_in_document - 1;
            //}

            int num_pages = page_end - page_begin + 1;

            req.search_results_mutex->lock();
            req.search_results->clear();
            *req.is_searching = true;
            req.search_results_mutex->unlock();

            if (req.start_page > page_end || req.start_page < page_begin) {
                req.start_page = page_begin;
            }

            int num_handled_pages = 0;
            int i = req.start_page;
            while (num_handled_pages < num_pages && !(*should_quit_pointer)) {
                {
                    std::lock_guard<std::mutex> lock(search_request_mutex);
                    if (cancel_active_search || pending_search_request.has_value()) break;
                }
                num_handled_pages++;

                fz_stext_page* stext_page = fz_new_stext_page_from_page_number(mupdf_context, doc, i, nullptr);

                std::vector<fz_stext_char*> flat_chars;
                get_flat_chars_from_stext_page(stext_page, flat_chars, false);
                std::wstring page_text;
                std::vector<int> page_begin_indices;
                flat_char_prism2(flat_chars, i, page_text, page_begin_indices);
                req.search_results_mutex->lock();

                std::vector<SearchResult> page_results;
                if (req.is_regex == false) {
                    page_results = search_text_with_index(page_text, page_begin_indices, req.search_term, search_case_sensitivity, 0, 0, 0);
                }
                else {
                    page_results = search_regex_with_index(page_text, page_begin_indices, req.search_term, search_case_sensitivity, 0, 0, 0);
                }

                for (auto& pr : page_results) {
                    pr.page = i;
                }

                req.search_results->insert(req.search_results->end(), page_results.begin(), page_results.end());
                req.search_results_mutex->unlock();

                if (num_handled_pages % 16 == 0) {
                    *req.percent_done = (float)num_handled_pages / num_pages;
                    //*invalidate_pointer = true;
                    emit search_advance();
                }

                fz_drop_stext_page(mupdf_context, stext_page);


                i++;
                if (i > page_end) {
                    i = page_begin;
                }
            }
            req.search_results_mutex->lock();
            *req.is_searching = false;
            //*invalidate_pointer = true;
            //if (on_search_invalidate) {
            //	on_search_invalidate();
            //}
            emit search_advance();
            req.search_results_mutex->unlock();
            {
                std::lock_guard<std::mutex> lock(search_request_mutex);
                active_search_path.clear();
                active_search_flag = nullptr;
                search_is_busy = false;
            }
            search_finished.notify_all();
        }
        else {
            search_is_busy = false;
            search_request_mutex.unlock();
            sleep_ms(100);
        }
    }
}

PdfRenderer::~PdfRenderer() {
}

fz_document* PdfRenderer::get_document_with_path(int thread_index, fz_context* mupdf_context, std::wstring path) {

    std::pair<int, std::wstring> document_id = std::make_pair(thread_index, path);

    {
        std::lock_guard<std::mutex> lock(opened_documents_mutex);
        if (opened_documents.find(document_id) != opened_documents.end()) {
            return opened_documents.at(document_id);
        }
    }

    fz_document* ret_val = nullptr;
    fz_try(mupdf_context) {
        //		ret_val = fz_open_document(mupdf_context, utf8_encode(path).c_str());
        ret_val = open_document_with_file_name(mupdf_context, path);

        if (fz_needs_password(mupdf_context, ret_val)) {
            if (document_passwords.find(path) != document_passwords.end()) {
                fz_authenticate_password(mupdf_context, ret_val, document_passwords[path].c_str());
            }
        }

        {

            std::lock_guard<std::mutex> lock(opened_documents_mutex);
            opened_documents[make_pair(thread_index, path)] = ret_val;
        }
    }
    fz_catch(mupdf_context) {
        std::wcout << "Error: could not open document" << std::endl;
    }

    return ret_val;
}

void PdfRenderer::refresh_worker_documents(int thread_index, fz_context* context, std::uint64_t& seen_generation) {
    const auto generation = document_invalidation_generation.load(std::memory_order_relaxed);
    if (generation == seen_generation) return;

    // Only the owning worker can be using these documents. Other workers and
    // search may be using their own copies, so never drop their entries here.
    std::lock_guard<std::mutex> lock(opened_documents_mutex);
    for (auto it = opened_documents.begin(); it != opened_documents.end();) {
        if (it->first.first == thread_index) {
            fz_drop_document(context, it->second);
            it = opened_documents.erase(it);
        } else {
            ++it;
        }
    }
    seen_generation = generation;
}

void PdfRenderer::delete_old_pixmaps(int thread_index, fz_context* mupdf_context) {
    // this function should only be called from the worker thread
    pixmap_drop_mutex[thread_index].lock();
    for (size_t i = 0; i < pixmaps_to_drop[thread_index].size(); i++) {
        fz_try(mupdf_context) {
            fz_drop_pixmap(mupdf_context, pixmaps_to_drop[thread_index][i]);
        }
        fz_catch(mupdf_context) {
            std::wcout << "Error: could not drop pixmap" << std::endl;
        }
    }
    pixmaps_to_drop[thread_index].clear();
    pixmap_drop_mutex[thread_index].unlock();
}
void PdfRenderer::clear_cache() {
    delete_old_pages(false, true);
}

void PdfRenderer::run(int thread_index) {
    fz_context* mupdf_context = init_context();
    thread_contexts[thread_index] = mupdf_context;
    std::uint64_t seen_generation = 0;

    while (!(*should_quit_pointer)) {
        std::unique_lock<std::mutex> queue_lock(pending_requests_mutex);
        while (pending_render_requests.empty()) {
            thread_busy_status[thread_index] = false;
            queue_lock.unlock();
            refresh_worker_documents(thread_index, mupdf_context, seen_generation);
            cached_response_mutex.lock();
            for (int i = 0; i < cached_responses.size(); i++) {
                if ((cached_responses[i].thread == thread_index) && (cached_responses[i].texture == 0) && (cached_responses[i].pixmap == nullptr)) {
                    cached_responses[i].invalid = true;
                }
            }
            cached_response_mutex.unlock();
            delete_old_pixmaps(thread_index, mupdf_context);
            if (*should_quit_pointer) return;

            // Wake on new work. Keep the idle timeout for deferred pixmap
            // drops, document invalidation and shutdown.
            queue_lock.lock();
            render_requested.wait_for(queue_lock, std::chrono::milliseconds(100),
                [&] { return !pending_render_requests.empty() || *should_quit_pointer; });
            if (*should_quit_pointer) return;
        }
        if (*should_quit_pointer) break;
        //cout << "worker thread running ... pending requests: " << pending_render_requests.size() << endl;

        // Claim the worker before dequeue; cleanup can now purge the queue and
        // wait on this mutex without missing a request between those steps.
        thread_rendering_mutex[thread_index].lock();
        RenderRequest req = pending_render_requests[pending_render_requests.size() - 1];

        // if the request is already rendered, just return the previous result
        cached_response_mutex.lock();

        refresh_worker_documents(thread_index, mupdf_context, seen_generation);

        bool is_already_rendered = false;
        for (const auto& cached_rep : cached_responses) {
            if ((cached_rep.request == req) && (cached_rep.invalid == false)) is_already_rendered = true;
        }

        if (!is_already_rendered) {
            RenderResponse resp;
            resp.thread = thread_index;
            resp.request = req;
            resp.last_access_time = QDateTime::currentMSecsSinceEpoch();
            resp.texture = 0;
            resp.invalid = false;
            resp.pending = true;
            cached_responses.push_back(resp);
        }

        cached_response_mutex.unlock();
        pending_render_requests.pop_back();
        thread_busy_status[thread_index] = true;
        queue_lock.unlock();

        if (!is_already_rendered) {
            fz_pixmap* rendered_pixmap = nullptr;
            fz_page* page = nullptr;
            fz_device* draw_device = nullptr;
            fz_var(rendered_pixmap);
            fz_var(page);
            fz_var(draw_device);
            fz_try(mupdf_context) {
                fz_matrix transform_matrix = fz_pre_scale(fz_identity, req.zoom_level * req.display_scale, req.zoom_level * req.display_scale);
                fz_document* doc = get_document_with_path(thread_index, mupdf_context, req.path);

                //if (AUTO_EMBED_ANNOTATIONS) {
                //	fz_page* page = fz_load_page(mupdf_context, doc, req.page);
                //	rendered_pixmap = fz_new_pixmap_from_page_contents(mupdf_context, page, transform_matrix, fz_device_rgb(mupdf_context), 0);
                //	fz_drop_page(mupdf_context, page);
                //}
                //else {
                if (req.slice_index == -1) {
                    if (req.should_render_annotations) {
                        rendered_pixmap = fz_new_pixmap_from_page_number(mupdf_context, doc, req.page, transform_matrix, fz_device_rgb(mupdf_context), 0);
                    }
                    else {
                        page = fz_load_page(mupdf_context, doc, req.page);
                        rendered_pixmap = fz_new_pixmap_from_page_contents(mupdf_context, page, transform_matrix, fz_device_rgb(mupdf_context), 0);
                    }
                }
                else {
                    page = fz_load_page(mupdf_context, doc, req.page);
                    fz_rect rect = fz_bound_page(mupdf_context, page);

                    fz_irect bbox = get_index_irect(rect, req.slice_index, transform_matrix, req.num_h_slices, req.num_v_slices);

                    rendered_pixmap = fz_new_pixmap_with_bbox(mupdf_context, fz_device_rgb(mupdf_context), bbox, nullptr, 0); // todo: use alpha

                    fz_clear_pixmap_with_value(mupdf_context, rendered_pixmap, 0xFF);
                    draw_device = fz_new_draw_device(mupdf_context, transform_matrix, rendered_pixmap);

                    if (req.should_render_annotations) {
                        fz_run_page(mupdf_context, page, draw_device, fz_identity, nullptr); // todo: use cookie to report progress
                    }
                    else {
                        fz_run_page_contents(mupdf_context, page, draw_device, fz_identity, nullptr); // todo: use cookie to report progress
                    }

                    fz_close_device(mupdf_context, draw_device);

                }

                if (GAMMA != 1.0f) {
                    fz_gamma_pixmap(mupdf_context, rendered_pixmap, GAMMA);
                }

                RenderResponse resp;
                resp.thread = thread_index;
                resp.request = req;
                resp.texture = 0;
                resp.invalid = false;

                cached_response_mutex.lock();
                int index = get_pending_response_index_with_thread_index(req, thread_index);
                if (index >= 0) {
                    cached_responses[index].last_access_time = QDateTime::currentMSecsSinceEpoch();
                    cached_responses[index].pixmap = rendered_pixmap;
                    cached_responses[index].width = rendered_pixmap->w;
                    cached_responses[index].height = rendered_pixmap->h;
                    cached_responses[index].pending = false;
                    rendered_pixmap = nullptr; // Ownership transferred to the cache.
                }
                cached_response_mutex.unlock();
                emit render_advance();
            }
            fz_always(mupdf_context) {
                fz_drop_device(mupdf_context, draw_device);
                fz_drop_page(mupdf_context, page);
                fz_drop_pixmap(mupdf_context, rendered_pixmap);
            }
            fz_catch(mupdf_context) {
                // A failed request must not remain pending and block retries forever.
                std::lock_guard<std::mutex> lock(cached_response_mutex);
                int index = get_pending_response_index_with_thread_index(req, thread_index);
                if (index >= 0) cached_responses.erase(cached_responses.begin() + index);
                std::cerr << "Error: could not render page" << std::endl;
            }
        }
        thread_rendering_mutex[thread_index].unlock();

    }
}

void PdfRenderer::add_password(std::wstring path, std::string password) {
    document_passwords[path] = password;
    delete_old_pages(true, false);
}

bool operator==(const RenderRequest& lhs, const RenderRequest& rhs) {
    if (rhs.path != lhs.path) {
        return false;
    }
    if (rhs.slice_index != lhs.slice_index) {
        return false;
    }
    if (rhs.num_h_slices != lhs.num_h_slices) {
        return false;
    }
    if (rhs.num_v_slices != lhs.num_v_slices) {
        return false;
    }
    if (rhs.page != lhs.page) {
        return false;
    }
    if (rhs.zoom_level != lhs.zoom_level) {
        return false;
    }
    if (rhs.display_scale != lhs.display_scale) {
        return false;
    }
    if (rhs.should_render_annotations != lhs.should_render_annotations) {
        return false;
    }
    return true;
}


bool PdfRenderer::is_search_busy() {
    std::lock_guard<std::mutex> lock(search_request_mutex);
    return pending_search_request.has_value() || search_is_busy;

}
bool PdfRenderer::is_busy() {
    std::lock_guard<std::mutex> queue_lock(pending_requests_mutex);
    for (int i = 0; i < num_threads; i++) {
        if (thread_busy_status[i]) {
            return true;
        }
    }
    return pending_render_requests.size() > 0;
}

void PdfRenderer::cancel_widget_search(bool* searching_flag) {
    // The result vector, mutex and progress fields belong to the widget.
    // Other windows may still be searching the same document.
    std::unique_lock<std::mutex> lock(search_request_mutex);
    if (pending_search_request && pending_search_request->is_searching == searching_flag)
        pending_search_request.reset();
    if (active_search_flag == searching_flag) {
        cancel_active_search = true;
        search_finished.wait(lock, [&] { return active_search_flag != searching_flag; });
    }
}

void PdfRenderer::free_all_resources_for_document(std::wstring doc_path) {
    // Do not wait while holding either queue lock: active workers need them to
    // observe cancellation or finish dequeuing.
    std::optional<SearchRequest> canceled_pending;
    bool pending_shares_active_flag = false;
    {
        std::unique_lock<std::mutex> lock(search_request_mutex);
        if (pending_search_request && pending_search_request->path == doc_path) {
            canceled_pending = *pending_search_request;
            pending_shares_active_flag = active_search_flag == canceled_pending->is_searching;
            pending_search_request.reset();
        }
        if (active_search_path == doc_path) cancel_active_search = true;
        // The worker clears its active path only after its last access to the
        // caller's search state. A search of another path need not finish.
        search_finished.wait(lock, [&] { return active_search_path != doc_path; });
    }
    if (canceled_pending && !pending_shares_active_flag) {
        std::lock_guard<std::mutex> lock(*canceled_pending->search_results_mutex);
        *canceled_pending->is_searching = false;
    }
    {
        std::lock_guard<std::mutex> lock(pending_requests_mutex);
        pending_render_requests.erase(std::remove_if(pending_render_requests.begin(),
            pending_render_requests.end(), [&](const RenderRequest& req) { return req.path == doc_path; }),
            pending_render_requests.end());
    }

    for (int i = 0; i < num_threads; i++) thread_rendering_mutex[i].lock();

    {
        std::lock_guard<std::mutex> lock(cached_response_mutex);
        for (size_t i = cached_responses.size(); i-- > 0;) {
            const RenderResponse& resp = cached_responses[i];
            if (resp.request.path != doc_path) continue;
            if (resp.texture) textures_to_delete.push_back(resp.texture);
            else if (resp.pixmap) {
                std::lock_guard<std::mutex> drop_lock(pixmap_drop_mutex[resp.thread]);
                pixmaps_to_drop[resp.thread].push_back(resp.pixmap);
            }
            cached_responses.erase(cached_responses.begin() + i);
        }
    }
    {
        std::lock_guard<std::mutex> lock(opened_documents_mutex);
        // The last index belongs to the search worker.
        for (int i = 0; i <= num_threads; i++) {
            auto it = opened_documents.find(std::make_pair(i, doc_path));
            if (it != opened_documents.end()) {
                // All worker documents for this path are idle; the main-thread
                // context is a sibling of the contexts that opened them.
                fz_drop_document(context_to_clone, it->second);
                opened_documents.erase(it);
            }
        }
    }

    for (int i = 0; i < num_threads; i++) thread_rendering_mutex[i].unlock();
}

void PdfRenderer::debug() {
    cached_response_mutex.lock();
    for (auto resp : cached_responses) {
        std::wcout << resp.request.path << L" " << resp.request.page << " " << resp.request.slice_index << L" " << resp.request.zoom_level << "(" << resp.width << "*" << resp.height << ")" << std::endl;
    }
    std::wcout << "________________________________________\n";
    cached_response_mutex.unlock();
}

int PdfRenderer::get_pending_response_index_with_thread_index(const RenderRequest& req, int thread_index){
    // assumes we hold a lock on cached_response_mutex

    for (int i = 0; i < cached_responses.size(); i++) {
        if (cached_responses[i].pending && (cached_responses[i].request == req) && (cached_responses[i].thread == thread_index)) {
            return i;
        }
    }
    return -1;
}

void PdfRenderer::set_num_cached_pages(int n_cached_pages) {
    num_cached_pages = n_cached_pages;
}
