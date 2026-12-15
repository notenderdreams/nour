#include <GLFW/glfw3.h>
#include <stdio.h>

int main(void)
{
	int ok = glfwInit();
	printf("glfw %s: init %s\n", glfwGetVersionString(), ok ? "ok" : "failed");
	glfwTerminate();
	return ok ? 0 : 1;
}
