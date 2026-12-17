FROM python:3.13-slim
RUN pip install --no-cache-dir paho-mqtt==2.1.0 && mkdir /data && chown 10001:10001 /data
WORKDIR /app
COPY bridge.py .
USER 10001:10001
ENV BIND=0.0.0.0
CMD ["python", "-u", "bridge.py"]
