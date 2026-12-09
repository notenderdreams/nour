#include <cJSON.h>
#include <stdio.h>

int main(void)
{
	cJSON *j = cJSON_Parse("{\"name\":\"nour\",\"stars\":42}");
	if (!j) {
		return 1;
	}
	printf("name=%s stars=%d\n", cJSON_GetObjectItem(j, "name")->valuestring,
		   cJSON_GetObjectItem(j, "stars")->valueint);
	cJSON_Delete(j);
	return 0;
}
