// Proves an external consumer TU can compile AiChatDockWidget.h solely from SDK
// public headers without including any private AiCore/AiCoreUi headers.
#include "AiChatDockWidget.h"

int verifyDockHeaderStandaloneSize()
{
    return static_cast<int>(sizeof(AiChatDockWidget));
}
