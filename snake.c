#include "PmodJSTK2.h"
#include "PmodOLEDrgb.h"
#include "xil_cache.h"
#include "xil_printf.h"
#include "xparameters.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sleep.h"
#include "bitmap.h"
#include "xgpio.h" // Include the XGpio header file

#define WIDTH 12
#define HEIGHT 8
#define BOARD_CELLS (WIDTH * HEIGHT)

// Joystick thresholds (8-bit position, centre at 128)
#define JSTK_HIGH 200
#define JSTK_LOW (128 - (JSTK_HIGH - 128))

// Game tick pacing: a tick runs every `limit` main-loop passes. Each fruit
// shortens the period by TICK_LIMIT_STEP, never below TICK_LIMIT_MIN.
#define TICK_LIMIT_START 2000
#define TICK_LIMIT_STEP 17
#define TICK_LIMIT_MIN 200

// Busy-wait length that holds one seven-segment digit lit
#define DIGIT_HOLD_LOOPS 1000u

// Game-over screen: display passes between two joystick button polls. A poll
// is a slow SPI transfer that holds the last digit lit, so polling on every
// pass would make that digit visibly brighter. The gap also debounces.
#define RESTART_POLL_PASSES 50

// Seven-segment GPIO channels and the active-low "all anodes off" value
#define SSD_ANODE_CH 1
#define SSD_CATHODE_CH 2
#define SSD_ANODES_OFF 0xFF

#ifdef __MICROBLAZE__
#define CPU_CLOCK_FREQ_HZ (XPAR_CPU_CORE_CLOCK_FREQ_HZ)
#else
#define CPU_CLOCK_FREQ_HZ (XPAR_PS7_CORTEXA9_0_CPU_CLK_FREQ_HZ)
#endif
static PmodOLEDrgb oledrgb;
static PmodJSTK2 joystick;
static XGpio ssd; /* The Instance of the GPIO Driver */

static u8 rgbUserFont[] = {
    0x00, 0x04, 0x02, 0x1F, 0x02, 0x04, 0x00, 0x00, // 0x00
    0x0E, 0x1F, 0x15, 0x1F, 0x17, 0x10, 0x1F, 0x0E, // 0x01
    0x00, 0x1F, 0x11, 0x00, 0x00, 0x11, 0x1F, 0x00, // 0x0
    0x00, 0x00, 0x3C, 0x3C, 0x3C, 0x3C, 0x00, 0x00, // 0x3
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF  // 0x04
};                                                  // This table defines 5 user characters, although only one is used

static const u32 pattern[14] = {0xC0, 0xF9, 0xA4, 0xB0, 0x99, 0x92, 0x82, 0xF8, 0x80, 0x98, 0xFF, 0xBF, 0x9C, 0xC6};
static const u32 anode[8] = {0xFE, 0xFD, 0xFB, 0xF7, 0xEF, 0xDF, 0xBF, 0x7F};

static char promptText[] = "Move JSTK";
static char gameOverText[] = "Game over!";
static char restartText[] = "Press btn";

enum Direction
{
    STOP = 0,
    LEFT,
    RIGHT,
    UP,
    DOWN
};

struct SnakeGame
{
    int gameOver;
    int score;
    int snakeX, snakeY;
    int fruitX, fruitY;
    int tailX[BOARD_CELLS], tailY[BOARD_CELLS];
    int tailLength;
    enum Direction dir;
};

// The one game instance. It is static, not a DemoRun() local, because the two
// tail arrays take about 800 bytes, more than a small bare-metal stack should
// carry underneath the logic() and place_fruit() frames.
static struct SnakeGame gameState;

static int DemoInitialize(void);
static void DemoRun(void);
static void DemoCleanup(void);
static void EnableCaches(void);
static void DisableCaches(void);
static void busy_wait(unsigned int loops);
static void show_digit(int position, int digit);
static void show_score(int score);
static void draw_prompt(void);
static int restart_pressed(void);
static void play_round(struct SnakeGame *game);
static void game_over_screen(struct SnakeGame *game);
static int place_fruit(struct SnakeGame *game);
static void setup(struct SnakeGame *game);
static int logic(struct SnakeGame *game);
static enum Direction next_direction(enum Direction cur, u8 x, u8 y);
static int speed_up(int limit);

// Spin for a fixed number of iterations. The counter is volatile so the
// compiler cannot delete or shorten the loop at -O1 and above, which would
// otherwise change the seven-segment multiplex timing between Debug and
// Release builds.
static void busy_wait(unsigned int loops)
{
    for (volatile unsigned int n = 0; n < loops; n++)
        ;
}

// Drive one seven-segment digit. Anodes are blanked before the cathode
// pattern changes so the previous digit's segments never flash on the new
// digit (ghosting), then the selected anode is enabled.
static void show_digit(int position, int digit)
{
    XGpio_DiscreteWrite(&ssd, SSD_ANODE_CH, SSD_ANODES_OFF);
    XGpio_DiscreteWrite(&ssd, SSD_CATHODE_CH, pattern[digit % 10]);
    XGpio_DiscreteWrite(&ssd, SSD_ANODE_CH, anode[position]);
}

// One multiplex pass over the two score digits. Both digits are held for the
// same time so they are equally bright.
static void show_score(int score)
{
    show_digit(0, score % 10);
    busy_wait(DIGIT_HOLD_LOOPS);

    show_digit(1, (score / 10) % 10);
    busy_wait(DIGIT_HOLD_LOOPS);
}

// Put the fruit on a uniformly chosen cell not covered by the head or tail.
// Returns 0 when the snake covers the whole board and no cell is free.
static int place_fruit(struct SnakeGame *game)
{
    unsigned char used[BOARD_CELLS];
    int freeCells = BOARD_CELLS;

    memset(used, 0, sizeof used);
    used[game->snakeY * WIDTH + game->snakeX] = 1;
    for (int i = 0; i < game->tailLength; i++)
        used[game->tailY[i] * WIDTH + game->tailX[i]] = 1;
    for (int c = 0; c < BOARD_CELLS; c++)
        freeCells -= used[c];

    if (freeCells == 0)
        return 0;

    int pick = rand() % freeCells;
    for (int c = 0; c < BOARD_CELLS; c++)
    {
        if (used[c])
            continue;
        if (pick-- == 0)
        {
            game->fruitX = c % WIDTH;
            game->fruitY = c / WIDTH;
            break;
        }
    }
    return 1;
}

static void setup(struct SnakeGame *game)
{
    // Clear the whole struct so the tail arrays start in a defined state;
    // logic() reads tailX[0]/tailY[0] on the very first tick.
    memset(game, 0, sizeof *game);
    game->gameOver = 0;
    game->dir = STOP;
    game->snakeX = WIDTH / 2;
    game->snakeY = HEIGHT / 2;
    game->score = 0;
    game->tailLength = 0;
    // Never spawn the fruit on the head: eating while stopped would put a
    // tail segment under the head and end the game on the first tick.
    place_fruit(game);
}

static int logic(struct SnakeGame *game)
{
    int scored = 0;
    int prevX = game->tailX[0];
    int prevY = game->tailY[0];

    game->tailX[0] = game->snakeX;
    game->tailY[0] = game->snakeY;

    if (game->snakeX == game->fruitX && game->snakeY == game->fruitY &&
        game->tailLength < BOARD_CELLS - 1)
    {
        scored = 1;
        game->score += 1;
        game->tailLength++;
    }

    for (int i = 1; i < game->tailLength; i++)
    {
        int prev2X = game->tailX[i];
        int prev2Y = game->tailY[i];
        game->tailX[i] = prevX;
        game->tailY[i] = prevY;
        prevX = prev2X;
        prevY = prev2Y;
    }

    switch (game->dir)
    {
    case LEFT:
        game->snakeX--;
        break;
    case RIGHT:
        game->snakeX++;
        break;
    case UP:
        game->snakeY--;
        break;
    case DOWN:
        game->snakeY++;
        break;
    case STOP:
    default:
        break;
    }

    if (game->snakeX < 0)
        game->snakeX = WIDTH - 1;
    if (game->snakeX >= WIDTH)
        game->snakeX = 0;
    if (game->snakeY < 0)
        game->snakeY = HEIGHT - 1;
    if (game->snakeY >= HEIGHT)
        game->snakeY = 0;

    for (int i = 0; i < game->tailLength; i++)
    {
        if (game->tailX[i] == game->snakeX && game->tailY[i] == game->snakeY)
            game->gameOver = 1;
    }

    // Respawn only after the tail has shifted and the head has moved, so the
    // free-cell check sees the body as it will be drawn. A full board has no
    // free cell left: end the game instead of searching forever.
    if (scored && !game->gameOver && !place_fruit(game))
        game->gameOver = 1;

    return scored;
}

// Map a joystick sample to a direction. Both axes are checked against the
// direction at the start of the tick so a diagonal input cannot turn the
// snake twice in one tick (for example UP to RIGHT to DOWN), which would be
// a 180 degree reversal into its own tail. The X axis wins on a diagonal.
static enum Direction next_direction(enum Direction cur, u8 x, u8 y)
{
    enum Direction next = cur;

    if (y > JSTK_HIGH && cur != LEFT)
        next = RIGHT;
    else if (y < JSTK_LOW && cur != RIGHT)
        next = LEFT;

    if (x > JSTK_HIGH && cur != UP)
        next = DOWN;
    else if (x < JSTK_LOW && cur != DOWN)
        next = UP;

    return next;
}

// Shorten the tick period after a fruit, clamped so `limit` stays positive.
static int speed_up(int limit)
{
    limit -= TICK_LIMIT_STEP;
    return limit < TICK_LIMIT_MIN ? TICK_LIMIT_MIN : limit;
}

static int DemoInitialize(void)
{
    EnableCaches();

    // Initialize the joystick device
    JSTK2_begin(
        &joystick,
        XPAR_PMODJSTK2_0_AXI_LITE_SPI_BASEADDR,
        XPAR_PMODJSTK2_0_AXI_LITE_GPIO_BASEADDR);

    // Set inversion register to invert only the Y axis
    JSTK2_setInversion(&joystick, 0, 1);

    OLEDrgb_begin(&oledrgb, XPAR_PMODOLEDRGB_0_AXI_LITE_GPIO_BASEADDR,
                  XPAR_PMODOLEDRGB_0_AXI_LITE_SPI_BASEADDR);

    int status = XGpio_Initialize(&ssd, XPAR_GPIO_0_DEVICE_ID); // Initialize GPIO
    if (status != XST_SUCCESS)
    {
        return status;
    }

    // AXI GPIO data registers reset to 0, which on the active-low display
    // means every anode on and every segment lit. Load blank values before
    // switching the pins to outputs so nothing flashes when they start
    // driving.
    XGpio_DiscreteWrite(&ssd, SSD_ANODE_CH, SSD_ANODES_OFF);
    XGpio_DiscreteWrite(&ssd, SSD_CATHODE_CH, pattern[10]);
    // The tri-state registers reset to all inputs, so set both channels
    // (anodes and cathodes) to outputs.
    XGpio_SetDataDirection(&ssd, SSD_ANODE_CH, 0x00);
    XGpio_SetDataDirection(&ssd, SSD_CATHODE_CH, 0x00);
    return XST_SUCCESS;
}

static void draw_prompt(void)
{
    OLEDrgb_SetCursor(&oledrgb, 1, 2);
    OLEDrgb_SetFontColor(&oledrgb, OLEDrgb_BuildRGB(255, 0, 0)); // Red font
    OLEDrgb_PutString(&oledrgb, promptText);
}

// True while either joystick button (stick press or trigger) is held down.
static int restart_pressed(void)
{
    JSTK2_DataPacket rawdata = JSTK2_getDataPacket(&joystick);

    return rawdata.Jstk != 0 || rawdata.Trigger != 0;
}

// Play one round: multiplex the score on every pass and run a game tick every
// `limit` passes until the snake hits itself or fills the board. `counter` and
// `limit` are locals, so every round starts again at the slowest tick period.
static void play_round(struct SnakeGame *game)
{
    int counter = 0, limit = TICK_LIMIT_START;

    OLEDrgb_Clear(&oledrgb);
    draw_prompt();

    while (!game->gameOver)
    {
        show_score(game->score);

        // >= rather than == so a limit that ever drops below the current
        // count still fires a tick instead of stalling until counter wraps.
        if (counter >= limit)
        {

            OLEDrgb_Clear(&oledrgb);

            if (game->dir == STOP)
            {
                draw_prompt();
            }
            // Get joystick x and y coordinate values
            JSTK2_Position position = JSTK2_getPosition(&joystick);
            // Get button states
            JSTK2_DataPacket rawdata = JSTK2_getDataPacket(&joystick);

            xil_printf(
                "X:%d\tY:%d snake: %d,%d\r\n",
                game->fruitX, game->fruitY,
                game->snakeX, game->snakeY);

            // Set led from btns and axis
            if (rawdata.Jstk != 0 || rawdata.Trigger != 0)
            {
                JSTK2_setLedRGB(&joystick, 0, 255, 0);
            }
            else
            {
                JSTK2_setLedRGB(&joystick, position.XData, 0, position.YData);
            }

            game->dir = next_direction(game->dir, position.XData, position.YData);

            int scored = logic(game);
            if (scored)
            {
                limit = speed_up(limit);
            }
            OLEDrgb_SetFontColor(&oledrgb, OLEDrgb_BuildRGB(0, 0, 255));
            OLEDrgb_SetCursor(&oledrgb, game->fruitX, game->fruitY);
            OLEDrgb_PutChar(&oledrgb, 1);

            OLEDrgb_SetFontColor(&oledrgb, OLEDrgb_BuildRGB(0, 255, 0));

            OLEDrgb_SetCursor(&oledrgb, game->snakeX, game->snakeY);
            OLEDrgb_PutChar(&oledrgb, 4);

            for (int k = 0; k < game->tailLength; k++)
            {
                OLEDrgb_SetCursor(&oledrgb, game->tailX[k], game->tailY[k]);
                OLEDrgb_PutChar(&oledrgb, 3);
            }
            counter = 0;
        }
        else
        {
            counter++;
        }
    }
}

// Game-over screen. Keeps the final score multiplexed on the seven-segment
// display (the score is read here, after the last tick, which may have
// scored) and waits for a joystick button press. Then resets the game with
// setup() and returns, so the caller goes straight back to play.
//
// The press is edge triggered: a button that is already down when the game
// ends has to be released first, otherwise the screen and the final score
// would be skipped without the player seeing them.
static void game_over_screen(struct SnakeGame *game)
{
    int passes = 0, released = 0;

    OLEDrgb_Clear(&oledrgb);

    OLEDrgb_SetFontColor(&oledrgb, OLEDrgb_BuildRGB(255, 0, 0));
    OLEDrgb_SetCursor(&oledrgb, 1, 4);
    OLEDrgb_PutString(&oledrgb, gameOverText);
    OLEDrgb_SetCursor(&oledrgb, 1, 6);
    OLEDrgb_PutString(&oledrgb, restartText);

    for (;;)
    {
        show_score(game->score);

        if (++passes < RESTART_POLL_PASSES)
            continue;
        passes = 0;

        if (!restart_pressed())
            released = 1;
        else if (released)
            break;
    }

    setup(game);
}

// Play round after round. Never returns: each game over waits for the restart
// button and then starts a fresh round. (The old game-over loop was bounded
// by `int i < 100000000000000`, which is always true and overflows a signed
// int, and it had no way back into the game.)
static void DemoRun(void)
{

    char ch;

    // Define the user definable characters
    for (ch = 0; ch < 5; ch++)
    {
        OLEDrgb_DefUserChar(&oledrgb, ch, &rgbUserFont[ch * 8]);
    }

    setup(&gameState); // Initialize the snake game

    for (;;)
    {
        play_round(&gameState);
        game_over_screen(&gameState);
    }
}

static void DemoCleanup(void)
{
    DisableCaches();
}

static void EnableCaches(void)
{
#ifdef __MICROBLAZE__
#ifdef XPAR_MICROBLAZE_USE_ICACHE
    Xil_ICacheEnable();
#endif
#ifdef XPAR_MICROBLAZE_USE_DCACHE
    Xil_DCacheEnable();
#endif
#endif
}

static void DisableCaches(void)
{
#ifdef __MICROBLAZE__
#ifdef XPAR_MICROBLAZE_USE_DCACHE
    Xil_DCacheDisable();
#endif
#ifdef XPAR_MICROBLAZE_USE_ICACHE
    Xil_ICacheDisable();
#endif
#endif
}

int main(void)
{
    if (DemoInitialize() != XST_SUCCESS)
    {
        xil_printf("Seven-segment GPIO init failed\r\n");
        DemoCleanup();
        return 1;
    }
    DemoRun(); // plays rounds forever, see DemoRun()
    DemoCleanup();
    return 0;
}
