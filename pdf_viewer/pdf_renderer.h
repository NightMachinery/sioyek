#pragma once

#include <vector>
#include <string>
#include <mupdf/fitz.h>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <cstdint>
#include <variant>
#include <unordered_map>
#include <map>
#include <optional>
#include <iostream>
#include <functional>
#include <thread>
#include <unordered_map>
#include <map>

#include <qobject.h>
#include <qtimer.h>
#include <QPointer>
#include <QElapsedTimer>
#include <QOpenGLWidget>

#include "book.h"


struct RenderRequest {
    std::wstring path;
    bool should_render_annotations = true;
    int page;
    float zoom_level;
    float display_scale;
    int slice_index = -1;
    int num_h_slices = 1;
    int num_v_slices = 1;
};

struct SearchRequest {
    std::wstring path;
    int start_page;
    std::wstring search_term;
    std::vector<SearchResult>* search_results;
    std::mutex* search_results_mutex;
    float* percent_done = nullptr;
    bool* is_searching = nullptr;
    std::optional<std::pair<int, int>> range;
    bool is_regex = false;
};

struct RenderResponse {
    RenderRequest request;
    qint64 last_access_time;
    int thread;
    fz_pixmap* pixmap = nullptr;
    int width = -1;
    int height = -1;
    GLuint texture = 0;
    bool invalid = false;
    bool pending = true;
};

bool operator==(const RenderRequest& lhs, const RenderRequest& rhs);

class PdfRenderer : public QObject {
    Q_OBJECT
        // A pointer to the mupdf context to clone.
        // Since the context should only be used from the thread that initialized it,
        // we can not simply clone the context in the initializer because the initializer
        // is called from the main thread. Instead, we just save a pointer to the context
        // in the initializer and then clone the context when run() is called in the worker
        //thread.
        fz_context* context_to_clone;

    std::vector<std::vector<fz_pixmap*>> pixmaps_to_drop;
    std::map<std::pair<int, std::wstring>, fz_document*> opened_documents;

    std::vector<RenderRequest> pending_render_requests;
    std::optional<SearchRequest> pending_search_request;
    std::vector<RenderResponse> cached_responses;
    // OpenGL objects can only be deleted while a shared context is current.
    std::vector<GLuint> textures_to_delete;
    std::vector<QPointer<QOpenGLWidget>> reader_widgets;
    QElapsedTimer hidden_timer;
    bool hidden_store_trimmed = false;
    std::vector<std::thread> worker_threads;
    std::thread search_thread;
    std::vector<bool> thread_busy_status;
    // Protected by search_request_mutex.
    bool search_is_busy = false;
    bool cancel_active_search = false;
    std::wstring active_search_path;
    bool* active_search_flag = nullptr;

    std::mutex opened_documents_mutex;
    std::mutex pending_requests_mutex;
    std::condition_variable render_requested;
    std::mutex search_request_mutex;
    std::mutex cached_response_mutex;
    std::vector<std::mutex> pixmap_drop_mutex;
    std::vector<fz_context*> thread_contexts;
    int num_cached_pages = 5;
    // pages kept in the cache on top of num_cached_pages, for preloaded link targets
    int extra_cached_pages = 0;

    std::condition_variable search_finished;
    std::vector<std::mutex> thread_rendering_mutex;

    QTimer garbage_collect_timer;

    bool* should_quit_pointer = nullptr;
    std::atomic<std::uint64_t> document_invalidation_generation{0};

    int num_threads = 0;

    std::map<std::wstring, std::string> document_passwords;

    fz_context* init_context();
    void refresh_worker_documents(int thread_index, fz_context* context, std::uint64_t& seen_generation);
    fz_document* get_document_with_path(int thread_index, fz_context* mupdf_context, std::wstring path);
    GLuint try_closest_rendered_page(std::wstring doc_path, int page, bool should_render_annotations, int index, int num_h_slices, int num_v_slices, float zoom_level, float display_scale, int* page_width, int* page_height);
    void delete_old_pixmaps(int thread_index, fz_context* mupdf_context);
    void trim_render_cache(bool hidden);
    void collect_memory();
    void run(int thread_index);
    void run_search(int thread_index);
    int get_pending_response_index_with_thread_index(const RenderRequest& req, int thread_index);

public:
    bool no_rerender = false;

    PdfRenderer(int num_threads, bool* should_quit_pointer, fz_context* context_to_clone);
    ~PdfRenderer();
    void clear_cache();

    void start_threads();
    void join_threads();
    void cancel_widget_search(bool* searching_flag);
    void free_all_resources_for_document(std::wstring doc_path);

    bool is_busy();
    bool is_search_busy();
    //should only be called from the main thread
    void add_request(std::wstring document_path, int page, bool should_render_annotations, float zoom_level, float display_scale, int index, int num_h_slices, int num_v_slices);
    void add_request(std::wstring document_path,
        int page,
        std::wstring term,
        bool is_regex,
        std::vector<SearchResult>* out,
        float* percent_done,
        bool* is_searching,
        std::mutex* mut,
        std::optional<std::pair<int,
        int>> range = {});

    GLuint find_rendered_page(std::wstring path, int page, bool should_render_annotations, int index, int num_h_slices, int num_v_slices, float zoom_level, float display_scale, int* page_width, int* page_height);
    bool has_reusable_rendered_page(const RenderRequest& request);
    std::optional<RenderRequest> find_fallback_grid(const RenderRequest& request);
    GLuint find_cached_fallback(const RenderRequest& request, float display_zoom, int* width, int* height);
    void delete_old_pages(bool force_all = false, bool invalidate_all = false);
    void delete_queued_textures();
    void register_reader_widget(QOpenGLWidget* widget);
    void add_password(std::wstring path, std::string password);
    void debug();
    void set_num_cached_pages(int n_cached_pages);
    void set_extra_cached_pages(int n_extra_pages) { extra_cached_pages = n_extra_pages; }

signals:
    void render_advance();
    void search_advance();

};
