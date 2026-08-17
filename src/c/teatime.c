#include <pebble.h>

#define TICK_MS       1000
#define DONE_DWELL_MS 2000

#define NUM_OPTIONS 3

typedef enum {
  STATE_PICKER,
  STATE_RUNNING,
  STATE_DONE,
} AppState;

// Indexed the same way as the buttons they sit next to: up, select, down.
static const int s_option_seconds[NUM_OPTIONS] = { 60, 45, 30 };
static const char * const s_option_names[NUM_OPTIONS] = { "UP", "SELECT", "DOWN" };
static const char * const s_option_times[NUM_OPTIONS] = { "1:00", "0:45", "0:30" };

// Three pulses with the last one longer, so it reads as a deliberate "done"
// rather than a notification. 1040ms total, well under the 10000ms per-segment
// cap. Must be static: VibePattern holds the pointer, it doesn't copy.
static const uint32_t s_buzz_segments[] = { 200, 120, 200, 120, 400 };

static Window *s_window;

static TextLayer *s_title_layer;
static TextLayer *s_option_name_layers[NUM_OPTIONS];
static TextLayer *s_option_time_layers[NUM_OPTIONS];

static TextLayer *s_steeping_layer;
static TextLayer *s_countdown_layer;
static TextLayer *s_done_layer;

static AppState s_state;
static AppTimer *s_timer;  // NULL whenever nothing is pending
static time_t s_end_time;
static char s_countdown_text[16];

static void prv_tick(void *data);

// The handle is dead once it has fired or been cancelled, so nulling it is the
// only thing keeping a later cancel from touching freed memory.
static void prv_cancel_timer(void) {
  if (s_timer) {
    app_timer_cancel(s_timer);
    s_timer = NULL;
  }
}

static void prv_set_state(AppState state) {
  s_state = state;

  const bool picker = (state == STATE_PICKER);
  const bool running = (state == STATE_RUNNING);
  const bool done = (state == STATE_DONE);

  layer_set_hidden(text_layer_get_layer(s_title_layer), !picker);
  for (int i = 0; i < NUM_OPTIONS; i++) {
    layer_set_hidden(text_layer_get_layer(s_option_name_layers[i]), !picker);
    layer_set_hidden(text_layer_get_layer(s_option_time_layers[i]), !picker);
  }

  layer_set_hidden(text_layer_get_layer(s_steeping_layer), !running);
  layer_set_hidden(text_layer_get_layer(s_countdown_layer), !running);

  layer_set_hidden(text_layer_get_layer(s_done_layer), !done);
}

static void prv_show_remaining(int seconds) {
  snprintf(s_countdown_text, sizeof(s_countdown_text), "%d:%02d",
           seconds / 60, seconds % 60);
  text_layer_set_text(s_countdown_layer, s_countdown_text);
  layer_mark_dirty(text_layer_get_layer(s_countdown_layer));
}

static void prv_buzz(void) {
  VibePattern pattern = {
    .durations = s_buzz_segments,
    .num_segments = ARRAY_LENGTH(s_buzz_segments),
  };
  vibes_enqueue_custom_pattern(pattern);
  // QEMU has no haptics, so this log is the only evidence the buzz fired.
  APP_LOG(APP_LOG_LEVEL_INFO, "buzz fired");
}

static void prv_done_dwell(void *data) {
  s_timer = NULL;
  prv_set_state(STATE_PICKER);
}

static void prv_tick(void *data) {
  s_timer = NULL;

  // Derived from the absolute end time rather than a decrementing counter, so a
  // late tick can never accumulate into a wrong count.
  const int remaining = (int)(s_end_time - time(NULL));

  if (remaining <= 0) {
    prv_buzz();
    prv_set_state(STATE_DONE);
    s_timer = app_timer_register(DONE_DWELL_MS, prv_done_dwell, NULL);
    return;
  }

  prv_show_remaining(remaining);
  s_timer = app_timer_register(TICK_MS, prv_tick, NULL);
}

static void prv_start(int seconds) {
  prv_cancel_timer();
  s_end_time = time(NULL) + seconds;
  prv_show_remaining(seconds);
  prv_set_state(STATE_RUNNING);
  s_timer = app_timer_register(TICK_MS, prv_tick, NULL);
}

// While a timer is running the duration buttons are inert, so a stray press
// can't silently restart a steep. BACK is the one way out.
static void prv_option_click(int index) {
  if (s_state == STATE_PICKER) {
    prv_start(s_option_seconds[index]);
  }
}

static void prv_up_click_handler(ClickRecognizerRef recognizer, void *context) {
  prv_option_click(0);
}

static void prv_select_click_handler(ClickRecognizerRef recognizer, void *context) {
  prv_option_click(1);
}

static void prv_down_click_handler(ClickRecognizerRef recognizer, void *context) {
  prv_option_click(2);
}

static void prv_back_click_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_state == STATE_PICKER) {
    window_stack_pop(true);
    return;
  }
  prv_cancel_timer();
  prv_set_state(STATE_PICKER);
}

static void prv_click_config_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP, prv_up_click_handler);
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select_click_handler);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_down_click_handler);
  window_single_click_subscribe(BUTTON_ID_BACK, prv_back_click_handler);
}

static TextLayer *prv_make_text_layer(Layer *parent, GRect frame, const char *font_key,
                                      GTextAlignment alignment, GColor color) {
  TextLayer *layer = text_layer_create(frame);
  text_layer_set_background_color(layer, GColorClear);
  text_layer_set_text_color(layer, color);
  text_layer_set_font(layer, fonts_get_system_font(font_key));
  text_layer_set_text_alignment(layer, alignment);
  layer_add_child(parent, text_layer_get_layer(layer));
  return layer;
}

static void prv_window_load(Window *window) {
  Layer *window_layer = window_get_root_layer(window);
  const GRect bounds = layer_get_bounds(window_layer);

  // Round displays need more breathing room or the bezel clips the edges.
  const GRect content = grect_inset(bounds, GEdgeInsets(PBL_IF_ROUND_ELSE(14, 5)));

  const GColor accent = PBL_IF_COLOR_ELSE(GColorMintGreen, GColorWhite);

  // --- Picker ---
  const int16_t title_h = 24;
  s_title_layer = prv_make_text_layer(
      window_layer, GRect(content.origin.x, content.origin.y, content.size.w, title_h),
      FONT_KEY_GOTHIC_18_BOLD, GTextAlignmentCenter, accent);
  text_layer_set_text(s_title_layer, "TEA TIME");

  const int16_t rows_top = content.origin.y + title_h + PBL_IF_ROUND_ELSE(2, 6);
  const int16_t rows_h = content.size.h - (title_h + PBL_IF_ROUND_ELSE(2, 6));
  const int16_t row_h = rows_h / NUM_OPTIONS;

  for (int i = 0; i < NUM_OPTIONS; i++) {
    const int16_t row_y = rows_top + (i * row_h) + ((row_h - 28) / 2);

    s_option_time_layers[i] = prv_make_text_layer(
        window_layer, GRect(content.origin.x, row_y, content.size.w, 30),
        FONT_KEY_GOTHIC_24_BOLD, GTextAlignmentRight, GColorWhite);
    text_layer_set_text(s_option_time_layers[i], s_option_times[i]);

    s_option_name_layers[i] = prv_make_text_layer(
        window_layer, GRect(content.origin.x, row_y + 7, content.size.w, 20),
        FONT_KEY_GOTHIC_14, GTextAlignmentLeft, accent);
    text_layer_set_text(s_option_name_layers[i], s_option_names[i]);
  }

  // --- Countdown ---
  const int16_t mid_y = content.origin.y + (content.size.h / 2);

  s_steeping_layer = prv_make_text_layer(
      window_layer, GRect(content.origin.x, mid_y - 54, content.size.w, 22),
      FONT_KEY_GOTHIC_18, GTextAlignmentCenter, accent);
  text_layer_set_text(s_steeping_layer, "STEEPING");

  s_countdown_layer = prv_make_text_layer(
      window_layer, GRect(content.origin.x, mid_y - 30, content.size.w, 50),
      FONT_KEY_LECO_42_NUMBERS, GTextAlignmentCenter, GColorWhite);

  // --- Done ---
  s_done_layer = prv_make_text_layer(
      window_layer, GRect(content.origin.x, mid_y - 20, content.size.w, 40),
      FONT_KEY_GOTHIC_28_BOLD, GTextAlignmentCenter, GColorWhite);
  text_layer_set_text(s_done_layer, "Tea's ready");

  prv_set_state(STATE_PICKER);
}

static void prv_window_unload(Window *window) {
  // A pending timer would fire into destroyed layers.
  prv_cancel_timer();

  text_layer_destroy(s_title_layer);
  for (int i = 0; i < NUM_OPTIONS; i++) {
    text_layer_destroy(s_option_name_layers[i]);
    text_layer_destroy(s_option_time_layers[i]);
  }
  text_layer_destroy(s_steeping_layer);
  text_layer_destroy(s_countdown_layer);
  text_layer_destroy(s_done_layer);
}

static void prv_init(void) {
  s_window = window_create();
  window_set_background_color(s_window, PBL_IF_COLOR_ELSE(GColorDarkGreen, GColorBlack));
  window_set_click_config_provider(s_window, prv_click_config_provider);
  window_set_window_handlers(s_window, (WindowHandlers) {
    .load = prv_window_load,
    .unload = prv_window_unload,
  });
  window_stack_push(s_window, true);
}

static void prv_deinit(void) {
  prv_cancel_timer();
  window_destroy(s_window);
}

int main(void) {
  prv_init();
  app_event_loop();
  prv_deinit();
}
