/*
 * Host regression tests for snake.c.
 *
 * snake.c is compiled into this file against driver headers taken from
 * STUBS_DIR (see the Makefile), with the fake driver implementations below.
 * The fakes model the seven-segment GPIO, record what is drawn on the OLED
 * and replay scripted joystick input. Each case runs in a forked child under
 * a timeout, so a hang (for example a game-over screen that never exits) or
 * a crash counts as a failure instead of stopping the run, and no case can
 * leak state into the next one.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define main snake_main
#include "../snake.c"
#undef main

#define CHECK(cond)                                                          \
    do                                                                       \
    {                                                                        \
        if (!(cond))                                                         \
        {                                                                    \
            fprintf(stderr, "    %s:%d: CHECK(%s) failed\n", __FILE__,       \
                    __LINE__, #cond);                                        \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

/* ---- fake seven-segment GPIO ------------------------------------------------ */

#define GPIO_LOG_MAX 64
enum GpioOp { OP_WRITE, OP_DIR };
struct GpioEvent
{
    enum GpioOp op;
    unsigned ch;
    u32 val;
};
static struct GpioEvent gpioLog[GPIO_LOG_MAX]; /* first GPIO_LOG_MAX events */
static int gpioLogLen;
static int gpioInitStatus = XST_SUCCESS;

/* Display model. The data registers start at 0 like the real AXI GPIO. */
static u32 ssdCathodes, ssdAnodes;
static u32 ssdShown[2]; /* cathode pattern last lit on digit 0 and digit 1 */
static long ssdPasses;  /* how many times digit 0 was switched on */
static int ssdGhosts;   /* cathode changes made while an anode was on */

static void gpio_log(enum GpioOp op, unsigned ch, u32 val)
{
    if (gpioLogLen < GPIO_LOG_MAX)
    {
        gpioLog[gpioLogLen].op = op;
        gpioLog[gpioLogLen].ch = ch;
        gpioLog[gpioLogLen].val = val;
        gpioLogLen++;
    }
}

int XGpio_Initialize(XGpio *InstancePtr, u16 DeviceId)
{
    (void)InstancePtr;
    (void)DeviceId;
    return gpioInitStatus;
}
void XGpio_SetDataDirection(XGpio *InstancePtr, unsigned Channel, u32 DirectionMask)
{
    (void)InstancePtr;
    gpio_log(OP_DIR, Channel, DirectionMask);
}
void XGpio_DiscreteWrite(XGpio *InstancePtr, unsigned Channel, u32 Data)
{
    (void)InstancePtr;
    gpio_log(OP_WRITE, Channel, Data);
    if (Channel == SSD_CATHODE_CH)
    {
        if (Data != ssdCathodes && ssdAnodes != SSD_ANODES_OFF)
            ssdGhosts++;
        ssdCathodes = Data;
    }
    else if (Channel == SSD_ANODE_CH)
    {
        ssdAnodes = Data;
        for (int k = 0; k < 2; k++)
        {
            if (Data == anode[k])
            {
                ssdShown[k] = ssdCathodes;
                if (k == 0)
                    ssdPasses++;
            }
        }
    }
}

/* ---- fake joystick ---------------------------------------------------------- */

static JSTK2_Position jstkPos = {128, 128};
static u8 jstkButton, jstkTrigger;
static int jstkPolls;                /* JSTK2_getDataPacket calls */
static void (*jstkPositionHook)(void); /* runs before each position sample */
static void (*jstkPacketHook)(void);   /* runs before each button sample */

void JSTK2_begin(PmodJSTK2 *p, u32 s, u32 g) { (void)p; (void)s; (void)g; }
void JSTK2_setInversion(PmodJSTK2 *p, u8 x, u8 y) { (void)p; (void)x; (void)y; }
JSTK2_Position JSTK2_getPosition(PmodJSTK2 *p)
{
    (void)p;
    if (jstkPositionHook)
        jstkPositionHook();
    return jstkPos;
}
JSTK2_DataPacket JSTK2_getDataPacket(PmodJSTK2 *p)
{
    JSTK2_DataPacket r = {512, 512, 0, 0};
    (void)p;
    jstkPolls++;
    if (jstkPacketHook)
        jstkPacketHook();
    r.Jstk = jstkButton;
    r.Trigger = jstkTrigger;
    return r;
}
void JSTK2_setLedRGB(PmodJSTK2 *p, u8 r, u8 g, u8 b) { (void)p; (void)r; (void)g; (void)b; }

/* Push the stick fully one way, or centre it for STOP. In snake.c the Y axis
 * steers left/right and the X axis steers up/down. */
static void push(enum Direction d)
{
    jstkPos.XData = 128;
    jstkPos.YData = 128;
    if (d == RIGHT)
        jstkPos.YData = 255;
    else if (d == LEFT)
        jstkPos.YData = 0;
    else if (d == DOWN)
        jstkPos.XData = 255;
    else if (d == UP)
        jstkPos.XData = 0;
}

/* ---- fake OLED -------------------------------------------------------------- */

static int oledX, oledY;
static int drawnHeadX = -1, drawnHeadY = -1, drawnFruitX = -1, drawnFruitY = -1;
static int drawnTail;     /* tail segments drawn since the last clear */
static int drawnTailPrev; /* tail segments in the frame before the last clear */
static int gameOverTexts, restartTexts, promptTexts;
static void (*oledTextHook)(const char *s);

void OLEDrgb_begin(PmodOLEDrgb *p, u32 g, u32 s) { (void)p; (void)g; (void)s; }
void OLEDrgb_DefUserChar(PmodOLEDrgb *p, char ch, u8 *d) { (void)p; (void)ch; (void)d; }
void OLEDrgb_SetCursor(PmodOLEDrgb *p, int x, int y)
{
    (void)p;
    oledX = x;
    oledY = y;
}
void OLEDrgb_SetFontColor(PmodOLEDrgb *p, u16 c) { (void)p; (void)c; }
u16 OLEDrgb_BuildRGB(u8 r, u8 g, u8 b) { return (u16)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)); }
void OLEDrgb_PutString(PmodOLEDrgb *p, char *s)
{
    (void)p;
    if (strcmp(s, gameOverText) == 0)
        gameOverTexts++;
    else if (strcmp(s, restartText) == 0)
        restartTexts++;
    else if (strcmp(s, promptText) == 0)
        promptTexts++;
    if (oledTextHook)
        oledTextHook(s);
}
void OLEDrgb_PutChar(PmodOLEDrgb *p, char ch)
{
    (void)p;
    if (ch == 1)
    {
        drawnFruitX = oledX;
        drawnFruitY = oledY;
    }
    else if (ch == 4)
    {
        drawnHeadX = oledX;
        drawnHeadY = oledY;
    }
    else if (ch == 3)
    {
        drawnTail++;
    }
}
void OLEDrgb_Clear(PmodOLEDrgb *p)
{
    (void)p;
    drawnTailPrev = drawnTail;
    drawnTail = 0;
}
void xil_printf(const char *fmt, ...) { (void)fmt; }

/* ---- helpers ---------------------------------------------------------------- */

static int on_body(const struct SnakeGame *g, int x, int y)
{
    if (g->snakeX == x && g->snakeY == y)
        return 1;
    for (int i = 0; i < g->tailLength; i++)
        if (g->tailX[i] == x && g->tailY[i] == y)
            return 1;
    return 0;
}

/* Lay a straight horizontal snake of `len` tail segments trailing left of a
 * head at (hx, hy), wrapping around the board edge. */
static void lay_snake(struct SnakeGame *g, int hx, int hy, int len, enum Direction dir)
{
    memset(g, 0, sizeof *g);
    g->snakeX = hx;
    g->snakeY = hy;
    g->dir = dir;
    g->tailLength = len;
    for (int i = 0; i < len; i++)
    {
        g->tailX[i] = ((hx - 1 - i) % WIDTH + WIDTH) % WIDTH;
        g->tailY[i] = hy;
    }
}

/* Lay a snake along a boustrophedon path over the board (row 0 left to
 * right, row 1 right to left, ...). The head sits on path cell 0, (0,0), and
 * the `len` tail segments follow on path cells 1..len. */
static void lay_path_snake(struct SnakeGame *g, int len, enum Direction dir)
{
    memset(g, 0, sizeof *g);
    g->dir = dir;
    g->tailLength = len;
    for (int n = 0; n <= len; n++)
    {
        int y = n / WIDTH;
        int k = n % WIDTH;
        int x = (y % 2 == 0) ? k : WIDTH - 1 - k;
        if (n == 0)
        {
            g->snakeX = x;
            g->snakeY = y;
        }
        else
        {
            g->tailX[n - 1] = x;
            g->tailY[n - 1] = y;
        }
    }
}

/* Everything setup() promises about a new game. */
static void check_fresh_game(const struct SnakeGame *g)
{
    CHECK(!g->gameOver && g->score == 0 && g->tailLength == 0 && g->dir == STOP);
    CHECK(g->snakeX == WIDTH / 2 && g->snakeY == HEIGHT / 2);
    for (int i = 0; i < BOARD_CELLS; i++)
        CHECK(g->tailX[i] == 0 && g->tailY[i] == 0);
    CHECK(g->fruitX >= 0 && g->fruitX < WIDTH && g->fruitY >= 0 && g->fruitY < HEIGHT);
    CHECK(!(g->fruitX == g->snakeX && g->fruitY == g->snakeY));
}

/* ---- game logic tests ------------------------------------------------------- */

static void test_setup_clears_state_and_fruit_not_on_head(void)
{
    for (unsigned seed = 0; seed < 2000; seed++)
    {
        struct SnakeGame g;
        memset(&g, 0xA5, sizeof g);
        srand(seed);
        setup(&g);
        check_fresh_game(&g);
    }
}

static void test_stopped_snake_survives_ticks(void)
{
    for (unsigned seed = 0; seed < 500; seed++)
    {
        struct SnakeGame g;
        srand(seed);
        setup(&g);
        for (int t = 0; t < 10; t++)
            CHECK(logic(&g) == 0);
        CHECK(!g.gameOver);
        CHECK(g.tailLength == 0);
    }
}

static void test_eat_grows_and_respawns_off_body(void)
{
    /* Head at (0,0) with up to 93 tail segments along the boustrophedon path,
     * moving UP so it wraps to (0,HEIGHT-1), the far end of the path, which
     * stays free. Covers short and nearly board-filling snakes. */
    for (unsigned seed = 0; seed < 3000; seed++)
    {
        struct SnakeGame g, before;
        int len = (int)(seed % (BOARD_CELLS - 2));
        srand(seed);
        lay_path_snake(&g, len, UP);
        g.fruitX = g.snakeX;
        g.fruitY = g.snakeY;
        before = g;
        int scored = logic(&g);
        CHECK(scored == 1);
        CHECK(g.score == 1);
        CHECK(g.tailLength == len + 1);
        CHECK(g.snakeX == 0 && g.snakeY == HEIGHT - 1);
        CHECK(!g.gameOver);
        /* The body is the old head followed by the whole old tail. */
        CHECK(g.tailX[0] == before.snakeX && g.tailY[0] == before.snakeY);
        for (int i = 0; i < len; i++)
            CHECK(g.tailX[i + 1] == before.tailX[i] && g.tailY[i + 1] == before.tailY[i]);
        CHECK(g.fruitX >= 0 && g.fruitX < WIDTH && g.fruitY >= 0 && g.fruitY < HEIGHT);
        CHECK(!on_body(&g, g.fruitX, g.fruitY));
    }
}

/* place_fruit() must be able to pick every free cell and nothing else. A
 * placement that always took, say, the first free cell would fail here. */
static void test_fruit_placement_reaches_every_free_cell(void)
{
    struct SnakeGame g;
    int hits[BOARD_CELLS] = {0};
    const int len = 40;

    lay_path_snake(&g, len, RIGHT);
    srand(12345);
    for (int n = 0; n < 20000; n++)
    {
        g.fruitX = -1;
        g.fruitY = -1;
        CHECK(place_fruit(&g) == 1);
        CHECK(g.fruitX >= 0 && g.fruitX < WIDTH && g.fruitY >= 0 && g.fruitY < HEIGHT);
        hits[g.fruitY * WIDTH + g.fruitX]++;
    }
    for (int c = 0; c < BOARD_CELLS; c++)
    {
        if (on_body(&g, c % WIDTH, c / WIDTH))
            CHECK(hits[c] == 0);
        else
            CHECK(hits[c] > 0);
    }
}

static void test_tail_follows_head(void)
{
    struct SnakeGame g;
    lay_snake(&g, 4, 2, 3, RIGHT);
    g.fruitX = 0;
    g.fruitY = 7;
    CHECK(logic(&g) == 0);
    CHECK(g.snakeX == 5 && g.snakeY == 2);
    CHECK(g.tailLength == 3);
    CHECK(g.tailX[0] == 4 && g.tailX[1] == 3 && g.tailX[2] == 2);
    CHECK(g.tailY[0] == 2 && g.tailY[1] == 2 && g.tailY[2] == 2);
    CHECK(g.fruitX == 0 && g.fruitY == 7);
    CHECK(!g.gameOver);
}

static void test_wraparound(void)
{
    struct SnakeGame g;
    lay_snake(&g, WIDTH - 1, 0, 0, RIGHT);
    g.fruitX = 3;
    g.fruitY = 3;
    logic(&g);
    CHECK(g.snakeX == 0 && g.snakeY == 0);
    g.dir = UP;
    logic(&g);
    CHECK(g.snakeX == 0 && g.snakeY == HEIGHT - 1);
    g.dir = LEFT;
    logic(&g);
    CHECK(g.snakeX == WIDTH - 1 && g.snakeY == HEIGHT - 1);
    g.dir = DOWN;
    logic(&g);
    CHECK(g.snakeX == WIDTH - 1 && g.snakeY == 0);
    CHECK(!g.gameOver);
}

static void test_self_collision_ends_game(void)
{
    struct SnakeGame g;
    lay_snake(&g, 5, 3, 4, LEFT); /* heading back into its own tail */
    g.fruitX = 0;
    g.fruitY = 7;
    logic(&g);
    CHECK(g.gameOver);
}

/* A snake circling a 2x2 block moves its head into the cell the end of its
 * tail leaves in the same tick. That is legal and must not end the game. */
static void test_cell_vacated_by_tail_is_safe(void)
{
    struct SnakeGame g;
    memset(&g, 0, sizeof g);
    g.snakeX = 0;
    g.snakeY = 0;
    g.tailLength = 3;
    g.tailX[0] = 0;
    g.tailY[0] = 1;
    g.tailX[1] = 1;
    g.tailY[1] = 1;
    g.tailX[2] = 1;
    g.tailY[2] = 0;
    g.dir = RIGHT;
    g.fruitX = 6;
    g.fruitY = 6;
    CHECK(logic(&g) == 0);
    CHECK(g.snakeX == 1 && g.snakeY == 0);
    CHECK(!g.gameOver);
    /* One segment longer and the same move bites the tail. */
    memset(&g, 0, sizeof g);
    g.tailLength = 4;
    g.tailX[0] = 0;
    g.tailY[0] = 1;
    g.tailX[1] = 1;
    g.tailY[1] = 1;
    g.tailX[2] = 1;
    g.tailY[2] = 0;
    g.tailX[3] = 2;
    g.tailY[3] = 0;
    g.dir = RIGHT;
    g.fruitX = 6;
    g.fruitY = 6;
    logic(&g);
    CHECK(g.gameOver);
}

/* Fill every cell but one with the snake, put the fruit on the head: after
 * eating, no free cell is left. This must end the game, not spin forever. */
static void test_full_board_terminates(void)
{
    struct SnakeGame g;
    lay_path_snake(&g, BOARD_CELLS - 2, UP); /* one cell (the last) left empty */
    g.fruitX = g.snakeX;
    g.fruitY = g.snakeY;
    srand(1);
    CHECK(logic(&g) == 1);
    CHECK(g.gameOver);
    CHECK(g.tailLength == BOARD_CELLS - 1);
}

/* With the tail at its maximum length there is no room to grow. Even if the
 * head sits on the fruit the tail arrays must not be written past the end. */
static void test_growth_is_capped_at_board_size(void)
{
    struct SnakeGame g;
    lay_path_snake(&g, BOARD_CELLS - 1, UP);
    g.fruitX = g.snakeX;
    g.fruitY = g.snakeY;
    CHECK(logic(&g) == 0);
    CHECK(g.tailLength == BOARD_CELLS - 1);
    CHECK(g.score == 0);
}

static void test_direction_no_reversal(void)
{
    const u8 lo = 0, mid = 128, hi = 255;
    /* Straight inputs */
    CHECK(next_direction(STOP, mid, hi) == RIGHT);
    CHECK(next_direction(STOP, mid, lo) == LEFT);
    CHECK(next_direction(STOP, hi, mid) == DOWN);
    CHECK(next_direction(STOP, lo, mid) == UP);
    CHECK(next_direction(RIGHT, mid, mid) == RIGHT);
    CHECK(next_direction(STOP, mid, mid) == STOP);
    /* Direct reversal is ignored */
    CHECK(next_direction(LEFT, mid, hi) == LEFT);
    CHECK(next_direction(RIGHT, mid, lo) == RIGHT);
    CHECK(next_direction(UP, hi, mid) == UP);
    CHECK(next_direction(DOWN, lo, mid) == DOWN);
    /* Diagonals: never the opposite of the current direction */
    const u8 v[3] = {lo, mid, hi};
    const enum Direction opp[5] = {STOP, RIGHT, LEFT, DOWN, UP};
    for (int d = LEFT; d <= DOWN; d++)
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                CHECK(next_direction((enum Direction)d, v[i], v[j]) != opp[d]);
    /* X axis still wins a valid diagonal */
    CHECK(next_direction(RIGHT, hi, hi) == DOWN);
}

/* The dead zone ends exactly at the thresholds: JSTK_HIGH and JSTK_LOW
 * themselves do nothing, one count further out turns. */
static void test_direction_thresholds(void)
{
    const u8 mid = 128;
    CHECK(JSTK_LOW == 56 && JSTK_HIGH == 200);
    CHECK(next_direction(STOP, mid, JSTK_HIGH) == STOP);
    CHECK(next_direction(STOP, mid, JSTK_HIGH + 1) == RIGHT);
    CHECK(next_direction(STOP, mid, JSTK_LOW) == STOP);
    CHECK(next_direction(STOP, mid, JSTK_LOW - 1) == LEFT);
    CHECK(next_direction(STOP, JSTK_HIGH, mid) == STOP);
    CHECK(next_direction(STOP, JSTK_HIGH + 1, mid) == DOWN);
    CHECK(next_direction(STOP, JSTK_LOW, mid) == STOP);
    CHECK(next_direction(STOP, JSTK_LOW - 1, mid) == UP);
}

static void test_speed_up_clamps(void)
{
    int limit = TICK_LIMIT_START;
    CHECK(speed_up(limit) == TICK_LIMIT_START - TICK_LIMIT_STEP);
    for (int i = 0; i < 1000; i++)
        limit = speed_up(limit);
    CHECK(limit == TICK_LIMIT_MIN);
    CHECK(limit > 0);
}

/* ---- display and init tests ------------------------------------------------- */

static void test_show_digit_blanks_before_pattern(void)
{
    gpioLogLen = 0;
    show_digit(1, 7);
    CHECK(gpioLogLen == 3);
    CHECK(gpioLog[0].op == OP_WRITE && gpioLog[0].ch == SSD_ANODE_CH && gpioLog[0].val == SSD_ANODES_OFF);
    CHECK(gpioLog[1].op == OP_WRITE && gpioLog[1].ch == SSD_CATHODE_CH && gpioLog[1].val == pattern[7]);
    CHECK(gpioLog[2].op == OP_WRITE && gpioLog[2].ch == SSD_ANODE_CH && gpioLog[2].val == anode[1]);
}

static void test_show_score_lights_both_digits(void)
{
    show_score(47);
    CHECK(ssdShown[0] == pattern[7] && ssdShown[1] == pattern[4]);
    show_score(5);
    CHECK(ssdShown[0] == pattern[5] && ssdShown[1] == pattern[0]);
    show_score(BOARD_CELLS - 1); /* the highest reachable score */
    CHECK(ssdShown[0] == pattern[5] && ssdShown[1] == pattern[9]);
    CHECK(ssdPasses == 3);
    CHECK(ssdGhosts == 0);
}

static void test_init_blanks_then_drives_both_channels(void)
{
    gpioLogLen = 0;
    gpioInitStatus = XST_SUCCESS;
    CHECK(DemoInitialize() == XST_SUCCESS);
    int dir1 = -1, dir2 = -1, blankA = -1, blankC = -1;
    for (int i = 0; i < gpioLogLen; i++)
    {
        if (gpioLog[i].op == OP_DIR && gpioLog[i].ch == SSD_ANODE_CH && gpioLog[i].val == 0)
            dir1 = i;
        if (gpioLog[i].op == OP_DIR && gpioLog[i].ch == SSD_CATHODE_CH && gpioLog[i].val == 0)
            dir2 = i;
        if (gpioLog[i].op == OP_WRITE && gpioLog[i].ch == SSD_ANODE_CH && gpioLog[i].val == SSD_ANODES_OFF && blankA < 0)
            blankA = i;
        if (gpioLog[i].op == OP_WRITE && gpioLog[i].ch == SSD_CATHODE_CH && gpioLog[i].val == 0xFF && blankC < 0)
            blankC = i;
    }
    CHECK(dir1 >= 0 && dir2 >= 0);
    CHECK(blankA >= 0 && blankA < dir1);
    CHECK(blankC >= 0 && blankC < dir2);
}

static void test_init_failure_is_reported(void)
{
    gpioLogLen = 0;
    gpioInitStatus = XST_FAILURE;
    CHECK(DemoInitialize() != XST_SUCCESS);
    CHECK(gpioLogLen == 0); /* no writes through an uninitialised driver */
    gpioLogLen = 0;
    CHECK(snake_main() != 0);
    CHECK(gpioLogLen == 0);
}

/* ---- game-over screen tests ------------------------------------------------- */

/* Button samples for successive polls: 0 nothing, 1 stick button, 2 trigger.
 * A poll past the end of the script fails the test. */
static const char *buttonScript;
static int buttonScriptLen;

static void play_button_script(void)
{
    CHECK(jstkPolls <= buttonScriptLen);
    jstkButton = buttonScript[jstkPolls - 1] == 1;
    jstkTrigger = buttonScript[jstkPolls - 1] == 2;
}

/* Run the game-over screen on a finished game with score 37 against a button
 * script whose last sample is the one expected to restart the game. */
static void run_game_over_screen(const char *script, int len)
{
    struct SnakeGame g;

    lay_snake(&g, 5, 3, 4, LEFT);
    g.gameOver = 1;
    g.score = 37;
    g.fruitX = 9;
    g.fruitY = 1;
    buttonScript = script;
    buttonScriptLen = len;
    jstkPacketHook = play_button_script;
    srand(7);

    game_over_screen(&g); /* a screen that never exits trips the timeout */

    /* It returned on the last scripted sample, not before and not after. */
    CHECK(jstkPolls == len);
    CHECK(gameOverTexts == 1 && restartTexts == 1);
    /* The final score stayed on the display the whole time, polled at the
     * documented pace, without ghosting. */
    CHECK(ssdShown[0] == pattern[7] && ssdShown[1] == pattern[3]);
    CHECK(ssdPasses == (long)len * RESTART_POLL_PASSES);
    CHECK(ssdGhosts == 0);
    check_fresh_game(&g);
}

static void test_game_over_waits_for_button_then_resets(void)
{
    static const char script[] = {0, 0, 0, 0, 1};
    run_game_over_screen(script, (int)sizeof script);
}

static void test_game_over_trigger_also_restarts(void)
{
    static const char script[] = {0, 2};
    run_game_over_screen(script, (int)sizeof script);
}

/* A button still held from play must not skip the screen: it has to be
 * released and pressed again. */
static void test_game_over_ignores_button_held_from_play(void)
{
    static const char script[] = {1, 1, 2, 0, 0, 1};
    run_game_over_screen(script, (int)sizeof script);
}

/* ---- whole game: play, die, restart, play again ----------------------------- */

enum Phase { PH_FIRST_ROUND, PH_GAME_OVER, PH_SECOND_ROUND };
static enum Phase phase;
static jmp_buf scenarioDone;
static int roundTicks;         /* ticks seen in the current round */
static long passesAtLastTick;  /* ssdPasses at the previous tick or round start */
static int biteStep;           /* progress through the three tail-biting turns */
static enum Direction biteFrom, biteTurn;
static int gameOverPolls, finalScore;

static enum Direction opposite(enum Direction d)
{
    static const enum Direction opp[5] = {STOP, RIGHT, LEFT, DOWN, UP};
    return opp[d];
}

/* Runs at the start of every game tick, before the joystick is sampled. */
static void scenario_tick(void)
{
    const struct SnakeGame *g = &gameState;
    long interval = ssdPasses - passesAtLastTick;
    int horizontal = g->dir == LEFT || g->dir == RIGHT;

    passesAtLastTick = ssdPasses;
    roundTicks++;

    CHECK(phase != PH_GAME_OVER); /* no game ticks behind the game-over screen */
    CHECK(!g->gameOver);
    CHECK(ssdGhosts == 0);
    /* The tick period follows the score of the current round only. */
    CHECK(interval == TICK_LIMIT_START - TICK_LIMIT_STEP * g->score + 1);
    CHECK(ssdShown[0] == pattern[g->score % 10] && ssdShown[1] == pattern[g->score / 10]);
    if (roundTicks > 1)
    {
        /* The previous frame drew the state the game is in now. */
        CHECK(drawnHeadX == g->snakeX && drawnHeadY == g->snakeY);
        CHECK(drawnFruitX == g->fruitX && drawnFruitY == g->fruitY);
        CHECK(drawnTailPrev == g->tailLength);
    }

    if (phase == PH_SECOND_ROUND)
    {
        if (roundTicks == 1)
        {
            push(RIGHT);
            return;
        }
        /* The new round is live: the snake left the centre going right. */
        CHECK(g->dir == RIGHT && g->score == 0 && g->tailLength == 0);
        CHECK(g->snakeX == WIDTH / 2 + 1 && g->snakeY == HEIGHT / 2);
        longjmp(scenarioDone, 1);
    }

    CHECK(roundTicks < 1000);
    if (g->tailLength < 4)
    {
        /* Steer to the fruit using 90 degree turns only: get into the fruit's
         * column first, then run along the column. Going straight always
         * arrives because the board wraps. A tail this short cannot be hit. */
        if (g->dir == STOP)
            push(RIGHT);
        else if (g->snakeX != g->fruitX)
            push(horizontal ? STOP : RIGHT);
        else if (g->snakeY != g->fruitY)
            push(horizontal ? DOWN : STOP);
        else
            push(STOP);
        return;
    }

    /* Four tail segments: turn three times the same way round a 2x2 block.
     * The third turn lands on the cell the head left four ticks ago, which
     * is still covered by tail segment 3. */
    if (biteStep == 0)
    {
        biteFrom = g->dir;
        biteTurn = horizontal ? DOWN : RIGHT;
        push(biteTurn);
    }
    else if (biteStep == 1)
    {
        push(opposite(biteFrom));
    }
    else
    {
        CHECK(biteStep == 2); /* a fourth tick means the bite did not end the game */
        push(opposite(biteTurn));
    }
    biteStep++;
}

/* Runs before every button sample. During play the buttons stay up. */
static void scenario_buttons(void)
{
    jstkButton = 0;
    if (phase != PH_GAME_OVER)
        return;
    gameOverPolls++;
    /* Nothing is reset until the button goes down. */
    CHECK(gameState.gameOver && gameState.score == finalScore);
    CHECK(ssdShown[0] == pattern[finalScore % 10] && ssdShown[1] == pattern[finalScore / 10]);
    CHECK(gameOverPolls <= 4);
    jstkButton = gameOverPolls == 4;
}

static void scenario_text(const char *s)
{
    if (strcmp(s, gameOverText) == 0)
    {
        CHECK(phase == PH_FIRST_ROUND);
        CHECK(gameState.gameOver);
        CHECK(biteStep == 3);
        finalScore = gameState.score;
        phase = PH_GAME_OVER;
    }
    else if (strcmp(s, promptText) == 0 && phase == PH_GAME_OVER)
    {
        /* The prompt is back, so the game-over screen has exited. It did so
         * on the press, and the game it hands back is a new one. */
        CHECK(gameOverPolls == 4);
        check_fresh_game(&gameState);
        phase = PH_SECOND_ROUND;
        roundTicks = 0;
        passesAtLastTick = ssdPasses;
    }
}

/* Drive main() through a whole first round that ends by biting the tail,
 * the game-over screen, a restart press and into a second round. */
static void test_restart_after_game_over_resumes_play(void)
{
    gpioInitStatus = XST_SUCCESS;
    jstkPositionHook = scenario_tick;
    jstkPacketHook = scenario_buttons;
    oledTextHook = scenario_text;
    srand(2024);

    if (setjmp(scenarioDone) == 0)
    {
        snake_main();
        CHECK(!"main returned while the game should still be running");
    }

    CHECK(phase == PH_SECOND_ROUND);
    CHECK(gameOverTexts == 1 && restartTexts == 1);
    CHECK(promptTexts >= 2); /* once per round at least */
    /* The first round sped the game up, so the full tick period checked in
     * the second round proves the speed was reset as well. */
    CHECK(finalScore >= 4);
}

/* ---- runner ----------------------------------------------------------------- */

#define TEST_TIMEOUT_S 30

struct TestCase
{
    const char *name;
    void (*fn)(void);
};

static const struct TestCase tests[] = {
    {"setup_clears_state_and_fruit_not_on_head", test_setup_clears_state_and_fruit_not_on_head},
    {"stopped_snake_survives_ticks", test_stopped_snake_survives_ticks},
    {"eat_grows_and_respawns_off_body", test_eat_grows_and_respawns_off_body},
    {"fruit_placement_reaches_every_free_cell", test_fruit_placement_reaches_every_free_cell},
    {"tail_follows_head", test_tail_follows_head},
    {"wraparound", test_wraparound},
    {"self_collision_ends_game", test_self_collision_ends_game},
    {"cell_vacated_by_tail_is_safe", test_cell_vacated_by_tail_is_safe},
    {"full_board_terminates", test_full_board_terminates},
    {"growth_is_capped_at_board_size", test_growth_is_capped_at_board_size},
    {"direction_no_reversal", test_direction_no_reversal},
    {"direction_thresholds", test_direction_thresholds},
    {"speed_up_clamps", test_speed_up_clamps},
    {"show_digit_blanks_before_pattern", test_show_digit_blanks_before_pattern},
    {"show_score_lights_both_digits", test_show_score_lights_both_digits},
    {"init_blanks_then_drives_both_channels", test_init_blanks_then_drives_both_channels},
    {"init_failure_is_reported", test_init_failure_is_reported},
    {"game_over_waits_for_button_then_resets", test_game_over_waits_for_button_then_resets},
    {"game_over_trigger_also_restarts", test_game_over_trigger_also_restarts},
    {"game_over_ignores_button_held_from_play", test_game_over_ignores_button_held_from_play},
    {"restart_after_game_over_resumes_play", test_restart_after_game_over_resumes_play},
};

int main(void)
{
    const int n = (int)(sizeof tests / sizeof tests[0]);
    int passed = 0;

    for (int i = 0; i < n; i++)
    {
        int status = 0;
        pid_t done;

        fflush(stdout);
        fflush(stderr);
        pid_t pid = fork();
        if (pid < 0)
        {
            /* Not running a case must never read as a pass. */
            printf("FAIL %s (fork: %s)\n", tests[i].name, strerror(errno));
            continue;
        }
        if (pid == 0)
        {
            alarm(TEST_TIMEOUT_S);
            tests[i].fn();
            exit(0);
        }
        do
            done = waitpid(pid, &status, 0);
        while (done < 0 && errno == EINTR);
        if (done != pid)
        {
            printf("FAIL %s (waitpid: %s)\n", tests[i].name, strerror(errno));
            continue;
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        {
            printf("PASS %s\n", tests[i].name);
            passed++;
        }
        else if (WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM)
            printf("FAIL %s (timeout after %d s)\n", tests[i].name, TEST_TIMEOUT_S);
        else if (WIFSIGNALED(status))
            printf("FAIL %s (signal %d)\n", tests[i].name, WTERMSIG(status));
        else
            printf("FAIL %s\n", tests[i].name);
    }
    printf("%d/%d passed\n", passed, n);
    return passed == n ? 0 : 1;
}
